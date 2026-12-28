#include "vx_engine.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>

#include "lua.h"
#include "lualib.h"
#include "luacode.h"

namespace vx {
namespace {

constexpr size_t kMaxOutputBytes = 1024 * 1024;
constexpr int kDefaultTimeoutMs = 15000;
constexpr int kLoadStackSlots = 220;

}  // namespace

struct Engine::Impl {
    lua_State* L = nullptr;
    std::mutex run_mutex;

    // Only valid while execute() is running on the worker thread.
    std::string* out = nullptr;
    std::chrono::steady_clock::time_point deadline;
    int timeout_ms = kDefaultTimeoutMs;
    bool interrupt_armed = false;

    void append(const std::string& text) {
        if (!out || text.empty()) return;
        if (out->size() >= kMaxOutputBytes) return;

        size_t room = kMaxOutputBytes - out->size();
        if (text.size() <= room) {
            out->append(text);
        } else {
            out->append(text.data(), room);
            if (out->size() >= 16 && out->compare(out->size() - 15, 15, "\n[output cut]\n") != 0) {
                if (room >= 15) {
                    out->replace(out->size() - 15, 15, "\n[output cut]\n");
                }
            }
        }
    }
};

namespace {

Engine::Impl* impl_of(lua_State* L) {
    return static_cast<Engine::Impl*>(lua_callbacks(L)->userdata);
}

void append_output(lua_State* L, const std::string& text) {
    if (auto* impl = impl_of(L)) impl->append(text);
}

std::string value_to_string(lua_State* L, int index) {
    size_t len = 0;
    const char* s = luaL_tolstring(L, index, &len);
    std::string result = s ? std::string(s, len) : std::string("nil");
    lua_pop(L, 1);  // luaL_tolstring pushes one string
    return result;
}

int join_args(lua_State* L, const char* prefix) {
    int n = lua_gettop(L);
    std::string line = prefix ? prefix : "";
    for (int i = 1; i <= n; ++i) {
        if (i > 1) line.push_back(' ');
        line += value_to_string(L, i);
    }
    line.push_back('\n');
    append_output(L, line);
    return 0;
}

int l_print(lua_State* L) {
    return join_args(L, "");
}

int l_warn(lua_State* L) {
    return join_args(L, "[WARN] ");
}

int l_identifyexecutor(lua_State* L) {
    lua_pushstring(L, "Vortex");
    lua_pushstring(L, "0.12.0");
    return 2;
}

int l_getgenv(lua_State* L) {
    // The executor keeps its own writable globals table.  Returning it makes
    // values persist between Execute clicks and lets several chunks share
    // state without touching Vortex's read-only tables.
    lua_pushvalue(L, LUA_GLOBALSINDEX);
    return 1;
}

int compile_and_push(lua_State* L, const char* source, size_t source_len, const char* chunk_name) {
    lua_CompileOptions options{};
    options.optimizationLevel = 1;
    options.debugLevel = 1;
    options.typeInfoLevel = 0;
    options.coverageLevel = 0;

    size_t bytecode_size = 0;
    char* bytecode = luau_compile(source, source_len, &options, &bytecode_size);
    if (!bytecode || bytecode_size == 0) {
        if (bytecode) free(bytecode);
        lua_pushnil(L);
        lua_pushstring(L, "compiler ran out of memory");
        return 2;  // function, error
    }

    int load_status = luau_load(L, chunk_name, bytecode, bytecode_size, 0);
    free(bytecode);
    if (load_status != 0) {
        // luau_load leaves the error message (or nil) on the stack.
        if (lua_gettop(L) < 1) lua_pushstring(L, "unknown compile error");
        if (lua_type(L, -1) != LUA_TSTRING) {
            lua_pop(L, 1);
            lua_pushstring(L, "compile error");
        }
        lua_pushnil(L);
        lua_insert(L, -2);  // function, error
        return 2;
    }
    return 1;  // function
}

int l_loadstring(lua_State* L) {
    size_t source_len = 0;
    const char* source = luaL_checklstring(L, 1, &source_len);
    const char* chunk_name = luaL_optlstring(L, 2, "=loadstring", nullptr);
    lua_settop(L, 2);
    return compile_and_push(L, source, source_len, chunk_name);
}

void timeout_interrupt(lua_State* L, int gc) {
    (void)gc;
    auto* impl = impl_of(L);
    if (!impl || !impl->interrupt_armed) return;
    if (std::chrono::steady_clock::now() >= impl->deadline) {
        // Raising from a safepoint unwinds to lua_pcall like a normal error.
        luaL_error(L, "script timed out after %d ms", impl->timeout_ms);
    }
}

// ---------------------------------------------------------------------------
// Small Roblox-like instance tree used by game / Instance.
// ---------------------------------------------------------------------------

// Registry keys hold the shared metatable and method table.  No C++ pointers
// escape into Lua, so a script cannot corrupt the host by changing a field.
constexpr const char* kRegistryMeta = "Vx.InstanceMeta";
constexpr const char* kRegistryMethods = "Vx.InstanceMethods";

void push_registry(lua_State* L, const char* key) {
    lua_getfield(L, LUA_REGISTRYINDEX, key);
}

// Absolute index of an instance table at `idx`.
bool is_instance(lua_State* L, int idx) {
    idx = lua_absindex(L, idx);
    if (lua_type(L, idx) != LUA_TTABLE) return false;
    lua_getfield(L, idx, "__className");
    bool ok = lua_type(L, -1) == LUA_TSTRING;
    lua_pop(L, 1);
    return ok;
}

std::string class_of(lua_State* L, int idx) {
    idx = lua_absindex(L, idx);
    lua_getfield(L, idx, "__className");
    size_t len = 0;
    const char* s = lua_tolstring(L, -1, &len);
    std::string result = s ? std::string(s, len) : std::string();
    lua_pop(L, 1);
    return result;
}

std::string name_of(lua_State* L, int idx) {
    idx = lua_absindex(L, idx);
    lua_getfield(L, idx, "__name");
    size_t len = 0;
    const char* s = lua_tolstring(L, -1, &len);
    std::string result = s ? std::string(s, len) : std::string();
    lua_pop(L, 1);
    return result;
}

void remove_child(lua_State* L, int parent, int child) {
    parent = lua_absindex(L, parent);
    child = lua_absindex(L, child);
    lua_getfield(L, parent, "__children");
    if (lua_type(L, -1) != LUA_TTABLE) {
        lua_pop(L, 1);
        return;
    }
    int arr = lua_gettop(L);
    int n = lua_objlen(L, arr);
    for (int i = 1; i <= n; ++i) {
        lua_rawgeti(L, arr, i);
        bool match = lua_rawequal(L, -1, child) != 0;
        lua_pop(L, 1);
        if (match) {
            for (int j = i; j < n; ++j) {
                lua_rawgeti(L, arr, j + 1);
                lua_rawseti(L, arr, j);
            }
            lua_pushnil(L);
            lua_rawseti(L, arr, n);
            break;
        }
    }
    lua_pop(L, 1);
}

void append_child(lua_State* L, int parent, int child) {
    parent = lua_absindex(L, parent);
    child = lua_absindex(L, child);
    lua_getfield(L, parent, "__children");
    if (lua_type(L, -1) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, parent, "__children");
    }
    int arr = lua_gettop(L);
    int n = lua_objlen(L, arr);
    lua_pushvalue(L, child);
    lua_rawseti(L, arr, n + 1);
    lua_pop(L, 1);
}

void set_parent(lua_State* L, int child, int parent) {
    child = lua_absindex(L, child);
    bool has_parent = !lua_isnoneornil(L, parent);
    if (has_parent) parent = lua_absindex(L, parent);

    // Already there?
    lua_getfield(L, child, "__parent");
    bool same_parent = has_parent ? (lua_rawequal(L, -1, parent) != 0) : (lua_type(L, -1) == LUA_TNIL);
    lua_pop(L, 1);
    if (same_parent) return;

    // Detach from the old parent.
    lua_getfield(L, child, "__parent");
    if (lua_type(L, -1) == LUA_TTABLE) {
        remove_child(L, lua_gettop(L), child);
    }
    lua_pop(L, 1);

    if (has_parent && is_instance(L, parent)) {
        lua_pushvalue(L, parent);
        lua_setfield(L, child, "__parent");
        append_child(L, parent, child);
    } else {
        lua_pushnil(L);
        lua_setfield(L, child, "__parent");
    }
}

void push_new_instance(lua_State* L, const char* class_name) {
    lua_newtable(L);

    lua_pushstring(L, class_name);
    lua_setfield(L, -2, "__className");

    lua_pushstring(L, class_name);
    lua_setfield(L, -2, "__name");

    lua_newtable(L);
    lua_setfield(L, -2, "__children");

    lua_newtable(L);
    lua_setfield(L, -2, "__props");

    lua_pushnil(L);
    lua_setfield(L, -2, "__parent");

    push_registry(L, kRegistryMeta);
    if (lua_type(L, -1) == LUA_TTABLE) {
        lua_setmetatable(L, -2);
    } else {
        lua_pop(L, 1);
    }
}

void push_service(lua_State* L, int game, const char* service_name);

// instance.__index(table, key)
int instance_index(lua_State* L) {
    // Upvalue 1 is the shared method table.
    size_t key_len = 0;
    const char* key = nullptr;
    if (lua_type(L, 2) == LUA_TSTRING) {
        key = lua_tolstring(L, 2, &key_len);
    }
    if (!key) {
        lua_pushnil(L);
        return 1;
    }

    // Methods win over data fields.
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushvalue(L, 2);
    lua_rawget(L, -2);
    if (!lua_isnil(L, -1)) {
        lua_remove(L, -2);
        return 1;
    }
    lua_pop(L, 2);

    if (key_len == 9 && memcmp(key, "ClassName", 9) == 0) {
        lua_getfield(L, 1, "__className");
        return 1;
    }
    if (key_len == 4 && memcmp(key, "Name", 4) == 0) {
        lua_getfield(L, 1, "__name");
        return 1;
    }
    if (key_len == 6 && memcmp(key, "Parent", 6) == 0) {
        lua_getfield(L, 1, "__parent");
        return 1;
    }

    std::string cls = class_of(L, 1);
    lua_getfield(L, 1, "__props");
    if (lua_type(L, -1) == LUA_TTABLE) {
        lua_pushvalue(L, 2);
        lua_rawget(L, -2);
        if (!lua_isnil(L, -1)) {
            lua_remove(L, -2);
            return 1;
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);  // __props

    // game.Workspace / game.Players access on the DataModel.
    if (cls == "DataModel" && key_len > 0 && key[0] != '_') {
        std::string service(key, key_len);
        push_service(L, 1, service.c_str());
        return 1;
    }

    lua_pushnil(L);
    return 1;
}

// instance.__newindex(table, key, value)
int instance_newindex(lua_State* L) {
    size_t key_len = 0;
    const char* key = nullptr;
    if (lua_type(L, 2) == LUA_TSTRING) key = lua_tolstring(L, 2, &key_len);
    if (!key) {
        luaL_error(L, "instance fields must be strings");
    }

    if (key_len == 6 && memcmp(key, "Parent", 6) == 0) {
        if (lua_isnoneornil(L, 3)) {
            lua_pushnil(L);
            set_parent(L, 1, 4);
        } else if (is_instance(L, 3)) {
            set_parent(L, 1, 3);
        } else {
            luaL_error(L, "Parent must be an Instance or nil");
        }
        return 0;
    }
    if (key_len == 4 && memcmp(key, "Name", 4) == 0) {
        lua_pushvalue(L, 3);
        lua_setfield(L, 1, "__name");
        return 0;
    }

    lua_getfield(L, 1, "__props");
    if (lua_type(L, -1) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, 1, "__props");
    }
    lua_pushvalue(L, 2);
    lua_pushvalue(L, 3);
    lua_rawset(L, -3);
    lua_pop(L, 1);
    return 0;
}

int instance_tostring(lua_State* L) {
    std::string n = name_of(L, 1);
    if (n.empty()) n = class_of(L, 1);
    lua_pushlstring(L, n.data(), n.size());
    return 1;
}

int instance_find_first_child(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    size_t want_len = 0;
    const char* want = luaL_checklstring(L, 2, &want_len);
    bool recursive = !lua_isnoneornil(L, 3) && lua_toboolean(L, 3) != 0;

    lua_getfield(L, 1, "__children");
    if (lua_type(L, -1) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_pushnil(L);
        return 1;
    }
    int arr = lua_gettop(L);
    int n = lua_objlen(L, arr);
    for (int i = 1; i <= n; ++i) {
        lua_rawgeti(L, arr, i);
        if (lua_type(L, -1) == LUA_TTABLE) {
            std::string child_name = name_of(L, lua_gettop(L));
            if (child_name.size() == want_len && memcmp(child_name.data(), want, want_len) == 0) {
                lua_remove(L, arr);  // keep child on top
                return 1;
            }
            if (recursive) {
                push_registry(L, kRegistryMethods);
                lua_getfield(L, -1, "FindFirstChild");
                lua_remove(L, -2);
                lua_pushvalue(L, -2);  // the child
                lua_pushvalue(L, 2);   // wanted name
                lua_pushboolean(L, 1);
                lua_call(L, 3, 1);
                if (!lua_isnil(L, -1)) {
                    lua_remove(L, -2);   // remove child copy
                    lua_remove(L, arr);  // remove children array
                    return 1;
                }
                lua_pop(L, 1);
            }
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    lua_pushnil(L);
    return 1;
}

int instance_wait_for_child(lua_State* L) {
    lua_settop(L, 2);
    return instance_find_first_child(L);
}

int instance_get_children(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_newtable(L);
    int out = lua_gettop(L);
    lua_getfield(L, 1, "__children");
    if (lua_type(L, -1) == LUA_TTABLE) {
        int arr = lua_gettop(L);
        int n = lua_objlen(L, arr);
        for (int i = 1; i <= n; ++i) {
            lua_rawgeti(L, arr, i);
            lua_rawseti(L, out, i);
        }
    }
    lua_pop(L, 1);
    return 1;
}

void push_descendants(lua_State* L, int inst, int out, int* next_index) {
    inst = lua_absindex(L, inst);
    out = lua_absindex(L, out);
    lua_getfield(L, inst, "__children");
    if (lua_type(L, -1) != LUA_TTABLE) {
        lua_pop(L, 1);
        return;
    }
    int arr = lua_gettop(L);
    int n = lua_objlen(L, arr);
    for (int i = 1; i <= n; ++i) {
        lua_rawgeti(L, arr, i);
        int child = lua_gettop(L);
        if (lua_type(L, child) == LUA_TTABLE) {
            lua_pushvalue(L, child);
            lua_rawseti(L, out, (*next_index)++);
            push_descendants(L, child, out, next_index);
        }
        lua_settop(L, arr);
    }
    lua_pop(L, 1);
}

int instance_get_descendants(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_newtable(L);
    int out = lua_gettop(L);
    int next = 1;
    push_descendants(L, 1, out, &next);
    return 1;
}

int instance_isa(lua_State* L) {
    const char* want = luaL_checkstring(L, 2);
    std::string cls = class_of(L, 1);
    bool result = cls == want || strcmp(want, "Instance") == 0;
    if (!result && strcmp(want, "BasePart") == 0) {
        result = cls == "Part" || cls == "MeshPart" || cls == "WedgePart" ||
                 cls == "SpawnLocation" || cls == "Seat" || cls == "CornerWedgePart";
    }
    if (!result && strcmp(want, "LuaSourceContainer") == 0) {
        result = cls == "Script" || cls == "LocalScript" || cls == "ModuleScript";
    }
    lua_pushboolean(L, result ? 1 : 0);
    return 1;
}

int instance_destroy(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_pushnil(L);
    set_parent(L, 1, 4);
    lua_pushnil(L);
    return 1;
}

void clone_instance(lua_State* L, int src) {
    src = lua_absindex(L, src);
    std::string cls = class_of(L, src);
    push_new_instance(L, cls.c_str());
    int clone = lua_gettop(L);

    std::string n = name_of(L, src);
    lua_pushlstring(L, n.data(), n.size());
    lua_setfield(L, clone, "__name");

    // Shallow copy of custom properties.
    lua_getfield(L, src, "__props");
    int src_props = lua_gettop(L);
    if (lua_type(L, src_props) == LUA_TTABLE) {
        lua_getfield(L, clone, "__props");
        int dst_props = lua_gettop(L);
        lua_pushnil(L);
        while (lua_next(L, src_props) != 0) {
            lua_pushvalue(L, -2);  // key
            lua_pushvalue(L, -2);  // value
            lua_rawset(L, dst_props);
            lua_pop(L, 1);  // pop value, keep key for lua_next
        }
        lua_pop(L, 1);
    }
    lua_pop(L, 1);

    // Deep copy of children.
    lua_getfield(L, src, "__children");
    int arr = lua_gettop(L);
    if (lua_type(L, arr) == LUA_TTABLE) {
        int count = lua_objlen(L, arr);
        for (int i = 1; i <= count; ++i) {
            lua_rawgeti(L, arr, i);
            int child = lua_gettop(L);
            if (lua_type(L, child) == LUA_TTABLE) {
                clone_instance(L, child);
                int new_child = lua_gettop(L);
                set_parent(L, new_child, clone);
                lua_pop(L, 1);  // new child
            }
            lua_settop(L, arr);
        }
    }
    lua_pop(L, 1);
}

int instance_clone(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_settop(L, 1);
    clone_instance(L, 1);
    return 1;
}

int instance_get_full_name(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    std::string full;
    lua_pushvalue(L, 1);
    int guard = 0;
    while (lua_type(L, -1) == LUA_TTABLE && guard++ < 64) {
        int cur = lua_gettop(L);
        std::string cls = class_of(L, cur);
        std::string n = name_of(L, cur);
        if (cls != "DataModel" && !n.empty()) {
            full = full.empty() ? n : (n + "." + full);
        }
        lua_getfield(L, cur, "__parent");
        lua_remove(L, cur);
    }
    lua_pop(L, 1);
    lua_pushlstring(L, full.data(), full.size());
    return 1;
}

int instance_set_parent(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    if (!lua_isnoneornil(L, 2) && !is_instance(L, 2)) {
        luaL_error(L, "Parent must be an Instance or nil");
    }
    set_parent(L, 1, 2);
    lua_pushnil(L);
    return 1;
}

int instance_clear_all_children(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_getfield(L, 1, "__children");
    if (lua_type(L, -1) == LUA_TTABLE) {
        int arr = lua_gettop(L);
        int n = lua_objlen(L, arr);
        for (int i = 1; i <= n; ++i) {
            lua_rawgeti(L, arr, i);
            if (is_instance(L, -1)) {
                lua_pushnil(L);
                lua_setfield(L, -2, "__parent");
            }
            lua_pop(L, 1);
        }
        lua_newtable(L);
        lua_setfield(L, 1, "__children");
    }
    lua_pop(L, 1);
    lua_pushnil(L);
    return 1;
}

int instance_new(lua_State* L) {
    const char* cls = luaL_checkstring(L, 1);
    if (cls[0] == '\0') luaL_error(L, "Instance.new needs a class name");
    if (strcmp(cls, "DataModel") == 0) luaL_error(L, "DataModel cannot be created with Instance.new");
    lua_settop(L, 2);
    std::string class_name(cls);
    push_new_instance(L, class_name.c_str());
    if (!lua_isnoneornil(L, 2)) {
        if (!is_instance(L, 2)) luaL_error(L, "second argument to Instance.new must be an Instance");
        set_parent(L, lua_gettop(L), 2);
    }
    return 1;
}

int players_get_players(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    lua_newtable(L);
    int out = lua_gettop(L);
    lua_getfield(L, 1, "__children");
    if (lua_type(L, -1) == LUA_TTABLE) {
        int arr = lua_gettop(L);
        int n = lua_objlen(L, arr);
        int count = 0;
        for (int i = 1; i <= n; ++i) {
            lua_rawgeti(L, arr, i);
            if (lua_type(L, -1) == LUA_TTABLE && class_of(L, -1) == "Player") {
                lua_rawseti(L, out, ++count);
            } else {
                lua_pop(L, 1);
            }
        }
    }
    lua_pop(L, 1);
    return 1;
}

int players_get_player_by_user_id(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    double want = luaL_checknumber(L, 2);
    lua_getfield(L, 1, "__children");
    if (lua_type(L, -1) == LUA_TTABLE) {
        int arr = lua_gettop(L);
        int n = lua_objlen(L, arr);
        for (int i = 1; i <= n; ++i) {
            lua_rawgeti(L, arr, i);
            if (lua_type(L, -1) == LUA_TTABLE) {
                lua_getfield(L, -1, "__props");
                lua_getfield(L, -1, "UserId");
                if (lua_type(L, -1) == LUA_TNUMBER && lua_tonumber(L, -1) == want) {
                    lua_pop(L, 2);
                    lua_remove(L, arr);
                    return 1;
                }
                lua_pop(L, 2);
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
    lua_pushnil(L);
    return 1;
}

int game_get_service(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    const char* name = luaL_checkstring(L, 2);
    if (name[0] == '\0') luaL_error(L, "GetService needs a service name");
    if (strcmp(class_of(L, 1).c_str(), "DataModel") != 0) {
        luaL_error(L, "GetService can only be called on game");
    }
    push_service(L, 1, name);
    return 1;
}

void push_service(lua_State* L, int game, const char* service_name) {
    game = lua_absindex(L, game);

    lua_getfield(L, game, "__services");
    if (lua_type(L, -1) != LUA_TTABLE) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, game, "__services");
    }
    int services = lua_gettop(L);

    lua_pushstring(L, service_name);
    lua_rawget(L, services);
    if (lua_type(L, -1) == LUA_TTABLE) {
        lua_remove(L, services);
        return;
    }
    lua_pop(L, 1);

    std::string name(service_name);
    push_new_instance(L, name.c_str());  // services, service
    int service = lua_gettop(L);
    lua_pushlstring(L, name.data(), name.size());
    lua_setfield(L, service, "__name");

    set_parent(L, service, game);

    if (name == "Players") {
        // A deterministic local player makes Players useful without a joined
        // server.  This is the executor's object model, not live game data.
        push_new_instance(L, "Player");  // services, service, player
        int player = lua_gettop(L);
        lua_pushliteral(L, "LocalPlayer");
        lua_setfield(L, player, "__name");

        lua_getfield(L, player, "__props");  // services, service, player, props
        lua_pushliteral(L, "UserId");
        lua_pushnumber(L, 1);
        lua_settable(L, -3);
        lua_pushliteral(L, "DisplayName");
        lua_pushliteral(L, "LocalPlayer");
        lua_settable(L, -3);
        lua_pop(L, 1);

        set_parent(L, player, service);
        lua_getfield(L, service, "__props");
        lua_pushliteral(L, "LocalPlayer");
        lua_pushvalue(L, player);
        lua_settable(L, -3);
        lua_pop(L, 1);

        // Give the local player a Character with a Humanoid so the instance
        // tree exercises property read/write, GetChildren and FindFirstChild.
        push_new_instance(L, "Model");
        int character = lua_gettop(L);
        lua_pushliteral(L, "Character");
        lua_setfield(L, character, "__name");

        push_new_instance(L, "Humanoid");
        int humanoid = lua_gettop(L);
        lua_pushliteral(L, "Humanoid");
        lua_setfield(L, humanoid, "__name");
        lua_getfield(L, humanoid, "__props");
        lua_pushliteral(L, "WalkSpeed");
        lua_pushnumber(L, 16);
        lua_settable(L, -3);
        lua_pop(L, 1);
        set_parent(L, humanoid, character);

        lua_getfield(L, player, "__props");
        lua_pushliteral(L, "Character");
        lua_pushvalue(L, character);
        lua_settable(L, -3);
        lua_pop(L, 1);

        lua_pop(L, 1);  // humanoid
        lua_pop(L, 1);  // character
        lua_pop(L, 1);  // player
    }

    lua_pushstring(L, service_name);
    lua_pushvalue(L, service);
    lua_rawset(L, services);

    lua_remove(L, services);  // leave only the service
}

void register_function(lua_State* L, int table, const char* name, lua_CFunction fn) {
    lua_pushcclosurek(L, fn, name, 0, nullptr);
    lua_setfield(L, table, name);
}

void install_environment(lua_State* L) {
    // Base libraries.  Remove anything that can end or escape the process.
    luaL_openlibs(L);

    static const char* blocked_globals[] = {
        "dofile", "loadfile", "require", "io", "package", "debug", "newproxy", nullptr};
    for (const char** p = blocked_globals; *p; ++p) {
        lua_pushnil(L);
        lua_setglobal(L, *p);
    }

    lua_getglobal(L, "os");
    if (lua_type(L, -1) == LUA_TTABLE) {
        static const char* blocked_os[] = {
            "execute", "exit", "remove", "rename", "tmpname", "setlocale", nullptr};
        for (const char** p = blocked_os; *p; ++p) {
            lua_pushnil(L);
            lua_setfield(L, -2, *p);
        }
    }
    lua_pop(L, 1);

    // Executor globals.
    lua_pushcclosurek(L, l_print, "print", 0, nullptr);
    lua_setglobal(L, "print");
    lua_pushcclosurek(L, l_warn, "warn", 0, nullptr);
    lua_setglobal(L, "warn");
    lua_pushcclosurek(L, l_loadstring, "loadstring", 0, nullptr);
    lua_setglobal(L, "loadstring");
    lua_pushcclosurek(L, l_getgenv, "getgenv", 0, nullptr);
    lua_setglobal(L, "getgenv");
    lua_pushcclosurek(L, l_identifyexecutor, "identifyexecutor", 0, nullptr);
    lua_setglobal(L, "identifyexecutor");

    // Shared instance method table and metatable.
    lua_newtable(L);  // methods
    int methods = lua_gettop(L);
    register_function(L, methods, "FindFirstChild", instance_find_first_child);
    register_function(L, methods, "WaitForChild", instance_wait_for_child);
    register_function(L, methods, "GetChildren", instance_get_children);
    register_function(L, methods, "GetDescendants", instance_get_descendants);
    register_function(L, methods, "IsA", instance_isa);
    register_function(L, methods, "Destroy", instance_destroy);
    register_function(L, methods, "Clone", instance_clone);
    register_function(L, methods, "GetFullName", instance_get_full_name);
    register_function(L, methods, "SetParent", instance_set_parent);
    register_function(L, methods, "ClearAllChildren", instance_clear_all_children);
    register_function(L, methods, "GetPlayers", players_get_players);
    register_function(L, methods, "GetPlayerByUserId", players_get_player_by_user_id);
    register_function(L, methods, "GetService", game_get_service);
    lua_pushvalue(L, methods);
    lua_setfield(L, LUA_REGISTRYINDEX, kRegistryMethods);

    lua_newtable(L);  // meta

    lua_pushvalue(L, methods);
    lua_pushcclosurek(L, instance_index, "__index", 1, nullptr);
    lua_setfield(L, -2, "__index");

    lua_pushcclosurek(L, instance_newindex, "__newindex", 0, nullptr);
    lua_setfield(L, -2, "__newindex");

    lua_pushcclosurek(L, instance_tostring, "__tostring", 0, nullptr);
    lua_setfield(L, -2, "__tostring");

    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, kRegistryMeta);
    lua_pop(L, 1);  // meta

    lua_pop(L, 1);  // methods

    // Instance global.
    lua_newtable(L);
    register_function(L, lua_gettop(L), "new", instance_new);
    lua_setglobal(L, "Instance");

    // game (DataModel) with a small set of useful services.
    push_new_instance(L, "DataModel");
    int game = lua_gettop(L);
    lua_pushliteral(L, "Game");
    lua_setfield(L, game, "__name");
    lua_newtable(L);
    lua_setfield(L, game, "__services");
    lua_pushvalue(L, game);
    lua_setglobal(L, "game");
    push_service(L, game, "Players");
    lua_pop(L, 1);
    push_service(L, game, "Workspace");
    lua_pop(L, 1);
    lua_pop(L, 1);  // game
}

}  // namespace

Engine::Engine() : impl_(new Impl()) {}

Engine::~Engine() {
    shutdown();
    delete impl_;
    impl_ = nullptr;
}

bool Engine::initialized() const {
    return impl_ && impl_->L != nullptr;
}

bool Engine::init(std::string* error) {
    if (!impl_) {
        if (error) *error = "engine allocation failed";
        return false;
    }
    if (impl_->L) return true;

    impl_->L = luaL_newstate();
    if (!impl_->L) {
        if (error) *error = "luaL_newstate failed";
        return false;
    }

    lua_callbacks(impl_->L)->userdata = impl_;
    lua_callbacks(impl_->L)->interrupt = timeout_interrupt;
    lua_callbacks(impl_->L)->panic = nullptr;

    install_environment(impl_->L);

    lua_settop(impl_->L, 0);
    return true;
}

void Engine::shutdown() {
    if (!impl_ || !impl_->L) return;
    lua_close(impl_->L);
    impl_->L = nullptr;
}

ExecResult Engine::execute(const std::string& source,
                           const std::string& chunk_name,
                           int timeout_ms) {
    ExecResult result;
    if (!impl_ || !impl_->L) {
        result.output = "[error] executor engine is not initialized\n";
        return result;
    }

    std::lock_guard<std::mutex> lock(impl_->run_mutex);
    lua_State* L = impl_->L;

    if (timeout_ms <= 0) timeout_ms = kDefaultTimeoutMs;
    impl_->out = &result.output;
    impl_->timeout_ms = timeout_ms;
    impl_->deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    impl_->interrupt_armed = false;

    auto started = std::chrono::steady_clock::now();
    bool ok = false;
    bool timed_out = false;

    try {
        lua_settop(L, 0);
        lua_checkstack(L, kLoadStackSlots);

        lua_CompileOptions options{};
        options.optimizationLevel = 1;
        options.debugLevel = 1;
        options.typeInfoLevel = 0;
        options.coverageLevel = 0;

        size_t bytecode_size = 0;
        char* bytecode = luau_compile(source.data(), source.size(), &options, &bytecode_size);
        if (bytecode && bytecode_size > 0) {
            std::string name = chunk_name.empty() ? "=vortex" : chunk_name;
            int load_status = luau_load(L, name.c_str(), bytecode, bytecode_size, 0);
            free(bytecode);

            if (load_status == 0) {
                impl_->deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
                impl_->interrupt_armed = true;
                int call_status = lua_pcall(L, 0, 0, 0);
                impl_->interrupt_armed = false;

                if (call_status == 0) {
                    ok = true;
                } else {
                    size_t len = 0;
                    const char* msg = lua_tolstring(L, -1, &len);
                    result.output += "[error] ";
                    if (msg) {
                        result.output.append(msg, len);
                    } else {
                        result.output += "(error object is a ";
                        result.output += lua_typename(L, lua_type(L, -1));
                        result.output += " value)";
                    }
                    result.output.push_back('\n');
                    if (result.output.find("script timed out after") != std::string::npos) {
                        timed_out = true;
                    }
                }
            } else {
                size_t len = 0;
                const char* msg = lua_tolstring(L, -1, &len);
                result.output += "[error] ";
                if (msg) {
                    result.output.append(msg, len);
                } else {
                    result.output += "compile error";
                }
                result.output.push_back('\n');
            }
        } else {
            if (bytecode) free(bytecode);
            result.output += "[error] compiler ran out of memory\n";
        }
    } catch (...) {
        impl_->interrupt_armed = false;
        ok = false;
        result.output += "[error] unexpected C++ exception in executor\n";
    }

    impl_->interrupt_armed = false;
    impl_->out = nullptr;
    lua_settop(L, 0);

    result.ok = ok;
    result.timed_out = timed_out;
    result.elapsed_ms = std::chrono::duration<double, std::milli>(
                            std::chrono::steady_clock::now() - started)
                            .count();
    return result;
}

}  // namespace vx

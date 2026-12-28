#include "vx_offsets.h"
#include <fstream>
#include <sstream>
#include <cstdlib>

namespace vxb {
static std::uintptr_t parseptr(const std::string& s){ if(s.rfind("0x",0)==0) return std::stoull(s,nullptr,16); return std::stoull(s); }
bool load_diag(const std::string& path, OffsetTable& t){
  std::ifstream f(path); if(!f) return false;
  std::string line;
  while(std::getline(f,line)){
    auto eq=line.find('='); if(eq==std::string::npos) continue;
    std::string k=line.substr(0,eq), v=line.substr(eq+1);
    if(k=="module_base") t.module_base=parseptr(v);
    else if(k=="game_ptr") t.game_ptr=parseptr(v);
    else if(k=="players_ptr") t.players_ptr=parseptr(v);
    else if(k=="local_player_ptr") t.local_player_ptr=parseptr(v);
    else if(k=="character_ptr") t.character_ptr=parseptr(v);
    else if(k=="humanoid_ptr") t.humanoid_ptr=parseptr(v);
    else if(k=="walkspeed") t.walkspeed=std::stod(v);
    else if(k=="off_name") t.off_name=(std::uint32_t)parseptr(v);
    else if(k=="off_classname") t.off_classname=(std::uint32_t)parseptr(v);
    else if(k=="off_parent") t.off_parent=(std::uint32_t)parseptr(v);
    else if(k=="off_children") t.off_children=(std::uint32_t)parseptr(v);
    else if(k=="off_walkspeed") t.off_walkspeed=(std::uint32_t)parseptr(v);
  }
  t.loaded = (t.game_ptr!=0);
  return t.loaded;
}
} // namespace vxb

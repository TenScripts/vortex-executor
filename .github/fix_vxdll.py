p = 'src/dll/vxdll.cpp'
s = open(p).read()

a = '        // On-demand hook dump: VxRun.exe --dump-hook writes dump_hook.trigger;'
b = '''        // On-demand RIP sampler: VxRun.exe --sample-rip writes sample.trigger.
        {
            std::wstring sp = vxipc::path_in_dir(dir, L"sample.trigger");
            if (vxipc::file_exists(sp)) {
                vxipc::delete_file(sp);
                vxb::sample_rip_histogram(dir, 40, 500);
                vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"sample.done"), "1");
            }
        }

        // On-demand hook dump: VxRun.exe --dump-hook writes dump_hook.trigger;'''
assert a in s
s = s.replace(a, b, 1)

c = '''                std::string before = hex24(reinterpret_cast<uintptr_t>(mod) + 0x2321420);
                if (!vxb::instance_hook_installed()) {
                    vxb::install_instance_hook(reinterpret_cast<uintptr_t>(mod));
                }
                vxb::set_instance_hook_enabled(true);
                vxb::publish_hook_meta(dir);
                std::string after = hex24(reinterpret_cast<uintptr_t>(mod) + 0x2321420);
                vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"hook_patch.txt"),
                                         "guard_before=" + before + "\\nguard_after=" + after + "\\n");
            } else if (ht == -1) {
                vxb::set_instance_hook_enabled(false);
                vxb::uninstall_instance_hook();
                vxb::publish_hook_meta(dir);
            }'''
d = '''                std::string before = hex24(reinterpret_cast<uintptr_t>(mod) + 0x2321420);
                std::string prop_before = hex24(reinterpret_cast<uintptr_t>(mod) + 0x2329030);
                if (!vxb::instance_hook_installed()) {
                    vxb::install_instance_hook(reinterpret_cast<uintptr_t>(mod));
                }
                if (!vxb::property_hook_installed()) {
                    vxb::install_property_hook(reinterpret_cast<uintptr_t>(mod));
                }
                vxb::set_instance_hook_enabled(true);
                vxb::set_property_hook_enabled(true);
                vxb::publish_hook_meta(dir);
                std::string after = hex24(reinterpret_cast<uintptr_t>(mod) + 0x2321420);
                std::string prop_after = hex24(reinterpret_cast<uintptr_t>(mod) + 0x2329030);
                vxipc::write_file_atomic(vxipc::path_in_dir(dir, L"hook_patch.txt"),
                                         "guard_before=" + before + "\\nguard_after=" + after + "\\n"
                                         "prop_before=" + prop_before + "\\nprop_after=" + prop_after + "\\n");
            } else if (ht == -1) {
                vxb::set_instance_hook_enabled(false);
                vxb::set_property_hook_enabled(false);
                vxb::uninstall_instance_hook();
                vxb::uninstall_property_hook();
                vxb::publish_hook_meta(dir);
            }'''
assert c in s
s = s.replace(c, d, 1)
open(p, 'w').write(s)
print('vxdll patched')

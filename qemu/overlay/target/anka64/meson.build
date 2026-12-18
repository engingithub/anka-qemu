anka_ss = ss.source_set()
anka_ss.add(files('cpu.c', 'translate.c'))
anka_ss.add(decodetree.process('insn.decode'))
anka_ss.add(cc.find_library('anka_fabric', dirs: [meson.project_build_root() / '..'], static: true))
target_arch += {'anka64': anka_ss}
target_system_arch += {'anka64': ss.source_set()}

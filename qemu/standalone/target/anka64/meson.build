anka_ss = ss.source_set()
anka_ss.add(files('cpu.c', 'translate.c'))
anka_ss.add(decodetree.process('insn.decode'))
target_arch += {'anka64': anka_ss}
target_system_arch += {'anka64': ss.source_set()}

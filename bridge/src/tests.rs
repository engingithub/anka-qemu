use super::*;

fn value(r: AfResult) -> u64 {
    assert_eq!(r.status, 0, "{r:?}");
    r.value
}

// Feed the same sequence to the ABI and a separate Fabric instance.
// Compare committed values and complete fault records, including tx identity.
#[test]
fn compare_direct_fabric_with_virtual_address_calls() {
    let m = value(af_create(4096));
    let d = value(af_domain(m));
    let c = value(af_context(m, d, 0));
    let o = value(af_object(m, 128, 32));
    let base = 0x1000;
    value(af_map(m, c, o, base));
    value(af_map(m, c, o, base + 32));
    value(af_grant(m, d, o, 2, 18, 3));

    let mut f = Fabric::new(4096);
    let domain = f.create_domain();
    let agent = AgentId(c);
    f.register_agent(agent, AgentKind::Cpu(CoreId(c)), domain);
    let object = f.alloc_object("control", 32, ObjectKind::Memory);
    assert!(f.place_object(object, 128));
    f.grant(domain, object, 2, 18, Permissions::RW).unwrap();
    let context = AccessContext {
        agent,
        domain,
        privilege: Privilege::User,
    };
    assert_eq!((d, o), (domain.0, object.0));
    let pc = 0x40;
    let expected = |mut e: FaultRecord| {
        e.pc = Some(pc);
        fault(&e, true)
    };
    for offset in 0..32 {
        for width in [Width::Byte, Width::Half, Width::Word, Width::Double] {
            let length = width.bytes();
            let n = length as u32;
            let req = MemoryRequest {
                context,
                object,
                offset,
                width,
                length,
                kind: AccessKind::Write,
            };
            let v = 0xfedcba9876543210u64 ^ offset;
            let store = af_store(m, c, pc, base + offset, n, v);
            if offset + length > 32 {
                // A mapping boundary fails locally, even with adjacent mappings.
                let translation = |kind| {
                    fault(
                        &FaultRecord {
                            agent,
                            domain,
                            privilege: Privilege::User,
                            transaction: TransactionId(0),
                            object: ObjectId(0),
                            generation: None,
                            offset: base + offset,
                            width,
                            length,
                            kind,
                            pc: Some(pc),
                            reason: FaultReason::TranslationFault,
                        },
                        false,
                    )
                };
                assert_eq!(store, translation(AccessKind::Write));
                assert_eq!(
                    af_load(m, c, pc, base + offset, n),
                    translation(AccessKind::Read)
                );
                if n == 8 {
                    assert_eq!(
                        af_exchange(m, c, pc, base + offset, v),
                        translation(AccessKind::Atomic)
                    );
                }
                continue;
            }
            let bytes = v.to_le_bytes()[..length as usize].to_vec();
            assert_eq!(
                store,
                f.execute_write(req, bytes)
                    .map_or_else(expected, |()| ok(0))
            );
            let load = af_load(m, c, pc, base + offset, n);
            let result = f.execute_read(MemoryRequest {
                kind: AccessKind::Read,
                ..req
            });
            assert_eq!(
                load,
                result.map_or_else(expected, |b| ok(b
                    .iter()
                    .rev()
                    .fold(0, |a, &x| (a << 8) | u64::from(x))))
            );
        }
    }
    value(af_destroy(m));
}

#include "anka_fabric.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

_Static_assert(sizeof(AfResult) == 112, "wrong ABI layout");
_Static_assert(sizeof(AfFault) == 96, "wrong fault layout");

static const char *scenario;
static unsigned checks;
#define CASE(label) do { scenario = label; puts("  " label); } while (0)
#define CHECK(condition) do { \
    ++checks; if (!(condition)) { \
        fprintf(stderr,"%s line %d: %s\n", scenario, __LINE__, #condition); exit(1); \
    } \
} while (0)

static AfResult expect(AfResult r, unsigned status, unsigned reason, const char *expr, int line) {
    ++checks;
    if (r.status != status || r.fault.reason != reason || (status != AF_OK && r.value)) {
        fprintf(stderr,"%s line %d: %s expected status/reason %u/%u, got %u/%u value=%" PRIu64 "\n",
                scenario, line, expr, status, reason, r.status, r.fault.reason, r.value);
        exit(1);
    }
    return r;
}
#define VALUE(expr) expect((expr), AF_OK, 0, #expr, __LINE__).value
#define STATUS(expr, s) ((void)expect((expr), (s), 0, #expr, __LINE__))
#define FAULT(expr, why) expect((expr), AF_FAULT, (why), #expr, __LINE__).fault
#define OK(expr) STATUS(expr, AF_OK)

int main(void) {
    CASE("machine and context lifetime");
    CHECK(af_version() == AF_ABI_VERSION);
    STATUS(af_create(0), AF_INVALID);
    uint64_t m = VALUE(af_create(65536)), d = VALUE(af_domain(m));
    uint64_t c = VALUE(af_context(m,d,AF_USER));
    uint64_t other = VALUE(af_domain(m)), outsider = VALUE(af_context(m,other,AF_SUPERVISOR));
    uint64_t second = VALUE(af_create(4096));
    STATUS(af_fetch(second,c,0),AF_INVALID);
    OK(af_destroy(second));
    STATUS(af_destroy(second),AF_INVALID);
    STATUS(af_context(m,d,3),AF_INVALID);
    STATUS(af_object(m,UINT64_MAX,2),AF_INVALID);
    const uint64_t text = VALUE(af_object(m,0,4096));
    const uint64_t data = VALUE(af_object(m,4096,64));
    const uint64_t va = 0x8000;
    STATUS(af_object(m,4096,1),AF_DENIED);
    OK(af_map(m,c,text,0));
    OK(af_map(m,c,data,va));
    OK(af_map(m,outsider,data,va));
    STATUS(af_map(m,c,data,va+1),AF_DENIED);
    STATUS(af_map(m,c,data,UINT64_MAX),AF_INVALID);

    CASE("active, sealed and executable text");
    OK(af_initialize(m,text,0,4,0x89abcdef));
    STATUS(af_grant(m,d,text,0,4096,AF_X),AF_DENIED);
    OK(af_grant(m,d,text,0,4096,AF_W));
    OK(af_seal(m,text));
    STATUS(af_initialize(m,text,0,4,0),AF_DENIED);
    STATUS(af_grant(m,d,text,0,4096,AF_W),AF_DENIED);
    STATUS(af_grant(m,d,text,0,4096,AF_A),AF_DENIED);
    OK(af_grant(m,d,text,0,4096,AF_R|AF_X));
    CHECK(VALUE(af_fetch(m,c,0)) == 0x89abcdef);
    (void)FAULT(af_store(m,c,8,0,4,0),AF_STALE_GENERATION);
    CHECK(VALUE(af_fetch(m,c,0)) == 0x89abcdef);
    AfFault f = FAULT(af_fetch(m,c,1),AF_ALIGNMENT);
    CHECK(!f.has_transaction && f.pc==1 && f.has_pc && f.kind==AF_FETCH);

    CASE("exact byte spans, truncation and little-endian values");
    OK(af_grant(m,d,data,0,16,AF_R|AF_W|AF_A));
    OK(af_grant(m,d,data,16,8,AF_R));
    STATUS(af_grant(m,d,data,0,8,0x101),AF_INVALID);
    STATUS(af_grant(m,d,data,63,2,AF_R),AF_DENIED);
    STATUS(af_load(m,c,4,va,3),AF_INVALID);
    OK(af_store(m,c,4,va,8,UINT64_C(0x1122334455667788)));
    CHECK(VALUE(af_load(m,c,8,va,1)) == 0x88);
    CHECK(VALUE(af_load(m,c,8,va+2,2)) == 0x5566);
    OK(af_store(m,c,8,va+1,1,0x1aa));
    OK(af_store(m,c,8,va+4,2,0x1bbcc));
    CHECK(VALUE(af_load(m,c,8,va+1,1)) == 0xaa);
    CHECK(VALUE(af_load(m,c,8,va+4,2)) == 0xbbcc);
    const uint64_t before = UINT64_C(0x1122bbcc5566aa88);
    CHECK(VALUE(af_load(m,c,8,va,8)) == before);

    CASE("domain isolation, range and permissions");
    f = FAULT(af_load(m,outsider,12,va+3,1),AF_NO_CAPABILITY);
    CHECK(f.domain==other && f.agent==outsider && f.privilege==AF_SUPERVISOR);
    CHECK(f.has_pc && f.pc==12 && f.has_transaction && !f.has_generation);
    CHECK(f.object==data && f.offset==3 && f.length==1 && f.width==1 && f.kind==AF_READ);
    f = FAULT(af_store(m,c,16,va+16,8,1),AF_WRONG_PERMISSION);
    CHECK(f.kind==AF_WRITE && f.offset==16 && f.width==8 && f.length==8);
    (void)FAULT(af_store(m,c,16,va+15,2,0xffff),AF_WRONG_PERMISSION);
    (void)FAULT(af_load(m,c,16,va+24,1),AF_WRONG_PERMISSION);
    f = FAULT(af_load(m,c,16,va+64,1),AF_TRANSLATION);
    CHECK(!f.has_transaction && f.offset==va+64 && f.pc==16);
    CHECK(VALUE(af_load(m,c,20,va+8,8)) == 0);

    CASE("atomic exchange and denied exchange");
    CHECK(VALUE(af_exchange(m,c,20,va,99)) == before);
    CHECK(VALUE(af_load(m,c,24,va,8)) == 99);
    f = FAULT(af_exchange(m,c,24,va+16,88),AF_WRONG_PERMISSION);
    CHECK(f.kind==AF_ATOMIC && f.privilege==AF_USER);
    CHECK(VALUE(af_load(m,c,24,va+16,8)) == 0);

#ifdef AF_TESTING
    CASE("invalid transaction spans and payload mismatch");
    (void)FAULT(af_test_prepare(m,c,data,0,0,12),AF_INVALID_SPAN);
    (void)FAULT(af_test_prepare(m,c,data,UINT64_MAX,2,12),AF_INVALID_SPAN);
    uint64_t ticket = VALUE(af_test_prepare(m,c,data,0,4,12));
    (void)FAULT(af_test_commit(m,ticket),AF_LENGTH_MISMATCH);
    CHECK(VALUE(af_test_peek(m,4096))==99);

    CASE("prepared store control and commit-time revocation");
    ticket = VALUE(af_test_prepare(m,c,data,0,8,100));
    CHECK(VALUE(af_test_peek(m,4096))==99);
    uint64_t previous = VALUE(af_test_commit(m,ticket));
    STATUS(af_test_commit(m,ticket),AF_INVALID);
    CHECK(VALUE(af_test_peek(m,4096))==100);
    ticket = VALUE(af_test_prepare(m,c,data,0,8,101));
    OK(af_revoke(m,data));
    f = FAULT(af_test_commit(m,ticket),AF_STALE_GENERATION);
    CHECK(f.has_transaction && f.transaction==previous+1 && f.has_generation && f.generation==0);
    CHECK(!f.has_pc && f.kind==AF_WRITE && f.object==data && f.domain==d);
    CHECK(VALUE(af_test_peek(m,4096))==100);
#endif

    CASE("repeated fetch after revocation");
    CHECK(VALUE(af_fetch(m,c,0)) == 0x89abcdef);
    OK(af_revoke(m,text));
    f = FAULT(af_fetch(m,c,0),AF_STALE_GENERATION);
    CHECK(f.has_pc && f.pc==0 && f.kind==AF_FETCH && f.width==4 && f.object==text);
    OK(af_close_context(m,c));
    STATUS(af_close_context(m,c),AF_INVALID);
    uint64_t fresh = VALUE(af_context(m,d,AF_USER));
    CHECK(fresh!=c);
    STATUS(af_fetch(m,c,0),AF_INVALID);
    OK(af_destroy(m));
    STATUS(af_fetch(m,fresh,0),AF_INVALID);
    printf("C Fabric bridge passed %u checks\n",checks);
    return 0;
}

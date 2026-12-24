#ifndef ANKA_RESOURCES_H
#define ANKA_RESOURCES_H
#define RESOURCE_VA_LIMIT (1u << 17)

typedef struct {
    uint64_t id, rights, len;
    uint8_t *data;
    bool pinned;
} ResourceObject;

typedef struct {
    uint64_t domain, va, off, len, rights;
    ResourceObject *object;
} ResourceMap;

typedef enum { STAGED_BANK, READY_BANK, ACTIVE_BANK, PARKED_BANK } ResourcePhase;

typedef struct {
    uint64_t id, domain, event, cause, read_id;
    ResourcePhase phase;
    ResourceObject *pinned;
    uint8_t *read_addr;
    CPUAnkaState cpu;
} ResourceBank;

typedef struct {
    uint64_t serial, ticks, *domains;
    ResourceObject *objects;
    ResourceMap *maps;
    ResourceBank *banks, *active, *selected;
} Resources;
#endif

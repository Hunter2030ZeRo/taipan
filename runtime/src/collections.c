#include "taipan/runtime.h"
#include "strings_internal.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Store the native value first, then the exact key bytes. No borrowed
// string pointers survive an insertion. A Set uses a zero-width value.
typedef struct Entry {
    struct Entry *next;
    uint64_t hash;
    size_t size;
    _Alignas(max_align_t) unsigned char data[];
} Entry;

typedef struct {
    Entry **buckets;
    size_t capacity, length, width;
    int text;
} Table;

static _Noreturn void fail(const char *message) {
    (void)write(STDERR_FILENO, message, strlen(message));
    _Exit(1);
}

static void *allocate(size_t count, size_t size) {
    void *data = calloc(count, size);
    if (!data) fail("Taipan runtime error: collection allocation failed\n");
    return data;
}

static uint64_t hash_bytes(const unsigned char *key, size_t size) {
    uint64_t hash = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < size; ++i)
        hash = (hash ^ key[i]) * UINT64_C(1099511628211);
    return hash;
}

static Entry **lookup(Table *table, const void *key, size_t size, uint64_t hash) {
    Entry **link = &table->buckets[hash % table->capacity];
    while (*link) {
        Entry *item = *link;
        if (item->hash == hash && item->size == size &&
            (!size || !memcmp(item->data + table->width, key, size))) break;
        link = &item->next;
    }
    return link;
}

static void grow(Table *table) {
    if (table->capacity > SIZE_MAX / 2 / sizeof(Entry *))
        fail("Taipan runtime error: collection capacity overflow\n");
    const size_t capacity = table->capacity ? 2 * table->capacity : 8;
    Entry **buckets = allocate(capacity, sizeof(Entry *));
    for (size_t i = 0; i < table->capacity; ++i) {
        Entry *entry = table->buckets[i];
        while (entry) {
            Entry *next = entry->next;
            size_t slot = entry->hash % capacity;
            entry->next = buckets[slot];
            buckets[slot] = entry;
            entry = next;
        }
    }
    free(table->buckets);
    table->buckets = buckets;
    table->capacity = capacity;
}

void *__taipan_collection_create(uint64_t width, int32_t text) {
    if (width > SIZE_MAX - sizeof(Entry)) fail("Taipan runtime error: collection value too large\n");
    Table *table = allocate(1, sizeof(Table));
    table->width = width;
    table->text = text;
    grow(table);
    return table;
}

static void release(Table *table, Entry *item) {
    if (table->text) {
        char *text;
        memcpy(&text, item->data, sizeof(text));
        __taipan_str_free(text);
    }
    free(item);
}

void __taipan_collection_free(void *handle) {
    Table *table = handle;
    for (size_t i = 0; i < table->capacity; ++i) {
        Entry *entry = table->buckets[i];
        while (entry) {
            Entry *next = entry->next;
            release(table, entry);
            entry = next;
        }
    }
    free(table->buckets);
    free(table);
}

int64_t __taipan_collection_length(const void *handle) {
    return (int64_t)((const Table *)handle)->length;
}

void *__taipan_collection_find(void *handle, const void *key, uint64_t size) {
    Entry *item = *lookup(handle, key, size, hash_bytes(key, size));
    return item ? item->data : NULL;
}

void *__taipan_collection_require(void *handle, const void *key, uint64_t size) {
    void *data = __taipan_collection_find(handle, key, size);
    if (!data) fail("Taipan runtime error: HashMap key not found\n");
    return data;
}

void *__taipan_collection_insert(void *handle, const void *key, uint64_t size) {
    Table *table = handle;
    if (size > SIZE_MAX - sizeof(Entry) - table->width)
        fail("Taipan runtime error: collection key too large\n");
    uint64_t hash = hash_bytes(key, size);
    Entry **link = lookup(table, key, size, hash);
    if (*link) return (*link)->data;
    if (table->length == table->capacity) {
        grow(table);
        link = lookup(table, key, size, hash);
    }
    Entry *item = allocate(1, sizeof(Entry) + table->width + size);
    item->size = size;
    item->hash = hash;
    if (size) memcpy(item->data + table->width, key, size);
    *link = item;
    ++table->length;
    return item->data;
}

int32_t __taipan_collection_remove(void *handle, const void *key, uint64_t size) {
    Table *table = handle;
    Entry **link = lookup(table, key, size, hash_bytes(key, size));
    Entry *item = *link;
    if (!item) return 0;
    *link = item->next;
    release(table, item);
    --table->length;
    return 1;
}

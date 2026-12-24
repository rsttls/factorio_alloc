// C++ allocation paths, built against shared libstdc++ and with
// -static-libstdc++ like Factorio, where operator new lives in the binary
// and the epilogue unwrapper must see through it
#include "model.h"

#include <cstddef>
#include <map>
#include <memory>
#include <new>
#include <string>
#include <unordered_map>
#include <vector>

struct Entity48 {
    uint64_t data[6];
};
struct Other48 {
    uint64_t data[6];
};
struct alignas(64) Line64 {
    uint64_t data[8];
};
struct alignas(128) Wide128 {
    uint64_t data[20];
};
struct alignas(4096) Page4096 {
    uint64_t data[10];
};

static volatile uintptr_t sink;

// Each constructor sits in its own 256 B PC bucket, like separate Factorio
// entity loaders. Adjacent small functions would share one bucket by design.
__attribute__((noinline, aligned(256))) static Entity48 *make_entity() {
    Entity48 *e = new Entity48();
    sink = (uintptr_t)e ^ 1;
    return e;
}

__attribute__((noinline, aligned(256))) static Other48 *make_other() {
    Other48 *o = new Other48();
    sink = (uintptr_t)o ^ 2;
    return o;
}

// The nothrow form of libstdc++ calls the throwing one, so two wrappers are on the way
__attribute__((noinline, aligned(256))) static Entity48 *make_entity_nothrow() {
    Entity48 *e = new (std::nothrow) Entity48();
    sink = (uintptr_t)e ^ 3;
    return e;
}

__attribute__((noinline, aligned(256))) static Other48 *make_other_nothrow() {
    Other48 *o = new (std::nothrow) Other48();
    sink = (uintptr_t)o ^ 4;
    return o;
}

template <class T> static bool p_ok(const T *p, size_t i) {
    const unsigned char *b = (const unsigned char *)p->data;
    for (size_t k = 0; k < sizeof(p->data); k++) {
        if (b[k] != (unsigned char)(i & 0xFF)) return false;
    }
    return true;
}

template <class T> static void check_aligned_new(size_t count) {
    std::vector<T *> v;
    for (size_t i = 0; i < count; i++) {
        T *p = new T();
        CHECK(((uintptr_t)p % alignof(T)) == 0, "new of align %zu gave %p", alignof(T), (void *)p);
        memset(p->data, (int)(i & 0xFF), sizeof(p->data));
        v.push_back(p);
    }
    for (size_t i = 0; i < count; i++) {
        CHECK(p_ok(v[i], i), "aligned object %zu corrupted", i);
        delete v[i];
    }
    T *arr = new T[33];
    CHECK(((uintptr_t)arr % alignof(T)) == 0, "new[] of align %zu gave %p", alignof(T), (void *)arr);
    delete[] arr;
}

static void containers(uint64_t seed) {
    uint64_t rng = seed;
    std::map<int, std::vector<int>> m;
    std::unordered_map<std::string, std::string> um;
    std::vector<std::unique_ptr<std::string>> owned;
    for (int i = 0; i < 200000; i++) {
        int k = (int)rng_below(&rng, 5000);
        uint64_t r = rng_below(&rng, 10);
        if (r < 4) {
            m[k].push_back(i);
        } else if (r < 6) {
            m.erase(k);
        } else if (r < 8) {
            um[std::to_string(k)] = std::string(rng_below(&rng, 300), (char)('a' + k % 26));
        } else if (r < 9) {
            um.erase(std::to_string(k));
        } else {
            owned.emplace_back(new std::string(rng_below(&rng, 5000), 'x'));
            if (owned.size() > 2000) owned.erase(owned.begin(), owned.begin() + 1000);
        }
    }
    for (auto &kv : um) {
        int k = std::stoi(kv.first);
        for (char c : kv.second) {
            if (c != (char)('a' + k % 26)) {
                CHECK(0, "unordered_map value for %d corrupted", k);
                break;
            }
        }
    }
    for (auto &kv : m) {
        for (size_t i = 1; i < kv.second.size(); i++) {
            if (kv.second[i] <= kv.second[i - 1]) {
                CHECK(0, "vector for key %d corrupted", kv.first);
                break;
            }
        }
    }
    std::vector<std::vector<char>> grow;
    for (int i = 0; i < 64; i++) {
        grow.emplace_back();
        for (int k = 0; k < 20000; k++) grow.back().push_back((char)(i + k));
    }
    for (int i = 0; i < 64; i++) {
        for (int k = 0; k < 20000; k++) {
            if (grow[i][k] != (char)(i + k)) {
                CHECK(0, "grown vector %d corrupted at %d", i, k);
                break;
            }
        }
    }
}

// The arguments go through a volatile so the compiler cannot elide the allocation
static volatile size_t huge_size = (size_t)1 << 50;
static volatile size_t odd_align = 24;

static void out_of_memory() {
    bool threw = false;
    try {
        char *p = new char[huge_size];
        sink = (uintptr_t)p;
    } catch (const std::bad_alloc &) {
        threw = true;
    }
    CHECK(threw, "new char[2^50] must throw std::bad_alloc");
    char *q = new (std::nothrow) char[huge_size];
    sink = (uintptr_t)q;
    CHECK(q == nullptr, "nothrow new of 2^50 must return nullptr");
    threw = false;
    try {
        void *p = ::operator new(huge_size, std::align_val_t(256));
        sink = (uintptr_t)p;
    } catch (const std::bad_alloc &) {
        threw = true;
    }
    CHECK(threw, "aligned operator new of 2^50 must throw");
    threw = false;
    try {
        void *p = ::operator new(100, std::align_val_t(odd_align));
        sink = (uintptr_t)p;
    } catch (const std::bad_alloc &) {
        threw = true;
    }
    CHECK(threw, "operator new with an alignment of 24 must throw");
    void *n = ::operator new(100, std::align_val_t(odd_align), std::nothrow);
    sink = (uintptr_t)n;
    CHECK(n == nullptr, "nothrow new with an alignment of 24 must return nullptr");
}

static int handler_calls;

static void handler_gives_up() {
    if (++handler_calls == 3) std::set_new_handler(nullptr);
}

static void handler_throws() {
    handler_calls++;
    throw std::bad_alloc();
}

// Every form of new runs the installed handler before it fails
static void new_handler() {
    for (int form = 0; form < 6; form++) {
        for (int throws = 0; throws < 2; throws++) {
            handler_calls = 0;
            std::set_new_handler(throws ? handler_throws : handler_gives_up);
            void *p = &handler_calls;
            bool threw = false;
            try {
                switch (form) {
                case 0: p = ::operator new(huge_size, std::nothrow); break;
                case 1: p = ::operator new[](huge_size, std::nothrow); break;
                case 2: p = ::operator new(huge_size, std::align_val_t(256), std::nothrow); break;
                case 3: p = ::operator new[](huge_size, std::align_val_t(256), std::nothrow); break;
                case 4: p = ::operator new(huge_size); break;
                case 5: p = ::operator new[](huge_size, std::align_val_t(256)); break;
                }
            } catch (const std::bad_alloc &) {
                threw = true;
            }
            std::set_new_handler(nullptr);
            CHECK(handler_calls == (throws ? 1 : 3), "new form %d ran the handler %d times", form, handler_calls);
            CHECK(threw == (form >= 4), "new form %d threw %d", form, threw);
            if (form < 4) CHECK(p == nullptr, "new form %d returned %p", form, p);
        }
    }
}

// True when operator new returns through leave, as in a libstdc++ built with
// frame pointers. The unwrapper only reads pop and add epilogues, which is
// what the libstdc++ linked into Factorio uses.
static bool new_returns_through_leave() {
    void *(*fn)(std::size_t) = &::operator new;
    const unsigned char *b = (const unsigned char *)fn;
    for (int i = 0; i < 64; i++) {
        // call rel32 or call *mem(%rip), then test %rax, %rax
        int len = b[i] == 0xe8 ? 5 : b[i] == 0xff && b[i + 1] == 0x15 ? 6 : 0;
        if (!len || b[i + len] != 0x48 || b[i + len + 1] != 0x85 || b[i + len + 2] != 0xc0) continue;
        const unsigned char *ep = b + i + len + 3;
        if (ep[0] == 0x74) ep += 2;
        else if (ep[0] == 0x0f && ep[1] == 0x84) ep += 6;
        else return false;
        for (int k = 0; k < 8; k++) {
            if (ep[k] == 0xc9 && ep[k + 1] == 0xc3) return true;
        }
        return false;
    }
    return false;
}

// Objects of two types with the same size but different construction sites
// must land in different dedicated arenas once both sites are hot
static void promotion(Entity48 *(*entity)(), Other48 *(*other)()) {
    if (!fa_test_arena_of) return;
    std::vector<Entity48 *> es;
    std::vector<Other48 *> os;
    for (int i = 0; i < 300; i++) {
        es.push_back(entity());
        os.push_back(other());
    }
    int ae = fa_test_arena_of(es.back());
    int ao = fa_test_arena_of(os.back());
    printf("cxx: Entity48 arena %d (dedicated %d), Other48 arena %d (dedicated %d)\n",
           ae, fa_test_arena_dedicated(ae), ao, fa_test_arena_dedicated(ao));
    bool leave = new_returns_through_leave();
    if (leave) printf("cxx: operator new returns through leave, the unwrapper cannot see through it, skipping the arena check\n");
    // A shift above 8 merges both 256 B aligned constructors into one bucket by design
    if (!leave && env_int("FA_PROMOTE", 32) > 0 && env_int("FA_UNWRAP", 1) == 1 && env_int("FA_PC_SHIFT", 8) <= 8) {
        CHECK(fa_test_arena_dedicated(ae) && fa_test_arena_dedicated(ao), "hot new sites were not promoted");
        CHECK(ae != ao, "two hot new sites share arena %d, operator new was not unwrapped", ae);
    }
    for (auto *e : es) delete e;
    for (auto *o : os) delete o;
}

static void sized_delete() {
    for (int i = 0; i < 1000; i++) {
        size_t n = 1 + (size_t)i * 37;
        void *p = ::operator new(n);
        memset(p, 1, n);
        ::operator delete(p, n);
        void *a = ::operator new(n, std::align_val_t(64));
        CHECK(((uintptr_t)a & 63) == 0, "aligned new(%zu, 64) misaligned", n);
        memset(a, 2, n);
        ::operator delete(a, n, std::align_val_t(64));
        void *nt = ::operator new(n, std::nothrow);
        CHECK(nt != nullptr, "nothrow operator new(%zu) returned nullptr", n);
        ::operator delete(nt, std::nothrow);
    }
}

int main() {
    uint64_t blocks = test_info().live_blocks;
    check_aligned_new<Line64>(5000);
    check_aligned_new<Wide128>(5000);
    check_aligned_new<Page4096>(300);
    containers(5);
    out_of_memory();
    new_handler();
    promotion(make_entity, make_other);
    promotion(make_entity_nothrow, make_other_nothrow);
    sized_delete();
    heap_check("cxx end");
    leak_check(blocks, 4); // output buffers
    return test_finish("cxx");
}

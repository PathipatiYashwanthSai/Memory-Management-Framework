#include "memory_context.hpp"

#include <cassert>
#include <cstring>
#include <iostream>
#include <string>

struct DemoObject {
    // Stores a string value so typed construction can be demonstrated.
    explicit DemoObject(std::string value) : value(std::move(value)) {}
    // Prints when the object is destroyed by pdelete or context cleanup.
    ~DemoObject() {
        std::cout << "destroying " << value << '\n';
    }

    std::string value;
};

// Exercises allocation, reuse, typed objects, and recursive context deletion.
int main() {
    using namespace memctx;

    MemoryContext* query = MemoryContextCreate("QueryContext", TopMemoryContext());
    MemoryContext* old = MemoryContextSwitchTo(query);

    void* nine_bytes = palloc(9);
    auto* first_header = reinterpret_cast<ChunkHeader*>(
        static_cast<unsigned char*>(nine_bytes) - sizeof(ChunkHeader));
    assert(first_header->capacity == 16);

    std::memset(nine_bytes, 0, first_header->capacity);
    pfree(nine_bytes);
    assert(query->retainedChunks() == 1);
    assert(query->liveChunks() == 0);

    void* reused = palloc(8);
    assert(reused == nine_bytes);

    auto* object = pnew<DemoObject>("typed object");
    pdelete(object);

    MemoryContext* child = MemoryContextCreate("ChildContext", query);
    MemoryContextSwitchTo(child);
    palloc(128);

    MemoryContextSwitchTo(old);
    MemoryContextDelete(query);

    std::cout << "memory context example finished\n";
    return 0;
}

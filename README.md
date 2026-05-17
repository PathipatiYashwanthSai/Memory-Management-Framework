# Memory Contexts

A small C++ implementation of a PostgreSQL-inspired memory context framework.

The framework lets callers allocate memory from named contexts, switch the
current allocation context, reuse released chunks, and clean up whole context
subtrees at once. It is intentionally single-threaded and educational, with a
small API surface that resembles PostgreSQL's `palloc`/`pfree` style.

## Goals

- Create named memory contexts dynamically.
- Organize contexts as a parent/child tree.
- Allocate memory from the current active context.
- Switch between contexts.
- Store metadata immediately before each returned user pointer.
- Reuse released chunks inside their owning context.
- Free actual memory only when the owning context is deleted.
- Recursively delete child contexts before deleting the parent context.
- Support typed C++ object construction and destruction.
- Keep payload sizes aligned to 8-byte boundaries.

## Project Layout

```text
.
├── CMakeLists.txt
├── README.md
├── examples
│   └── main.cpp
├── include
│   └── memory_context.hpp
└── src
    └── memory_context.cpp
```

## Core Idea

Each allocation is stored as:

```text
[ ChunkHeader metadata ][ aligned user payload ]
                       ^
                       returned pointer
```

The user receives a pointer to the payload, not the metadata. When `pfree(ptr)`
is called, the framework walks backward from the user pointer to find the
`ChunkHeader`.

```cpp
ChunkHeader* header =
    reinterpret_cast<ChunkHeader*>(
        static_cast<unsigned char*>(ptr) - sizeof(ChunkHeader));
```

That metadata identifies the owning `MemoryContext`, so a chunk can be returned
to the correct context even if the current context has changed.

## Alignment Rule

User payload capacity is always rounded up to a multiple of 8 bytes.

```cpp
capacity = (requested_size + 7) & ~std::size_t(7);
```

Examples:

```text
requested size -> payload capacity
1              -> 8
8              -> 8
9              -> 16
15             -> 16
16             -> 16
17             -> 24
```

The metadata is stored separately before the payload:

```text
total allocation size = sizeof(ChunkHeader) + aligned payload capacity
```

So if a user requests 9 bytes:

```text
payload capacity = 16
total allocation = sizeof(ChunkHeader) + 16
```

## Memory Context Tree

Contexts form a tree:

```text
TopMemoryContext
├── QueryContext
│   ├── ExecutorContext
│   └── PerTupleContext
└── CacheContext
```

Deleting a context deletes its children first, then frees its own chunks.

For example, deleting `QueryContext` deletes:

```text
QueryContext
├── ExecutorContext
└── PerTupleContext
```

before freeing `QueryContext` itself.

## Chunk Lifecycle

### Allocation

When a caller requests memory:

1. The requested size is rounded up to an 8-byte boundary.
2. The current context checks its available chunk queue.
3. If a reusable chunk has enough capacity, it is returned.
4. Otherwise, a new chunk is allocated from the system.
5. A pointer to the payload is returned to the caller.

### Release

When `pfree(ptr)` is called:

1. The framework finds the chunk metadata before `ptr`.
2. The owning context is read from the metadata.
3. If the chunk owns a typed object, its destructor is called.
4. The chunk is marked as not in use.
5. The chunk is pushed into the owning context's reusable queue.
6. The memory is retained by the context and is not returned to the OS yet.

### Reuse

If a later allocation requests a size that fits an available chunk:

```text
available_chunk.capacity >= requested_aligned_capacity
```

the chunk is reused.

### Context Deletion

When a context is deleted:

1. All child contexts are recursively deleted.
2. All live typed objects in the context are destructed.
3. All chunks owned by the context are returned to the OS.
4. The context object itself is deleted.

## Public API

All APIs live in the `memctx` namespace.

### `TopMemoryContext`

```cpp
MemoryContext* TopMemoryContext();
```

Returns the root memory context. It is created lazily the first time it is
requested.

### `CurrentMemoryContext`

```cpp
MemoryContext* CurrentMemoryContext();
```

Returns the context currently used by `palloc` and `pnew`.

### `MemoryContextCreate`

```cpp
MemoryContext* MemoryContextCreate(
    const std::string& name,
    MemoryContext* parent = CurrentMemoryContext());
```

Creates a new context. If no parent is provided, the current context becomes the
parent.

### `MemoryContextSwitchTo`

```cpp
MemoryContext* MemoryContextSwitchTo(MemoryContext* context);
```

Switches the active allocation context and returns the previous context.

Typical usage:

```cpp
MemoryContext* old = MemoryContextSwitchTo(query_context);

void* ptr = palloc(128);

MemoryContextSwitchTo(old);
```

### `MemoryContextReset`

```cpp
void MemoryContextReset(MemoryContext* context);
```

Marks all chunks in the context subtree as reusable. For typed objects, live
destructors are called.

This does not return memory to the OS. Memory remains retained by each context
for reuse.

### `MemoryContextDelete`

```cpp
void MemoryContextDelete(MemoryContext* context);
```

Deletes the context, recursively deletes child contexts, destructs live typed
objects, frees all chunks, and deletes the context object.

### `palloc`

```cpp
void* palloc(std::size_t size);
```

Allocates raw memory from the current memory context.

### `pfree`

```cpp
void pfree(void* ptr);
```

Releases a chunk back to its owning context. The memory is retained for reuse
until the owning context is deleted.

### `pnew`

```cpp
template <typename T, typename... Args>
T* pnew(Args&&... args);
```

Allocates memory from the current context and constructs a typed object using
placement new.

Example:

```cpp
auto* value = pnew<std::string>("hello");
```

### `pdelete`

```cpp
template <typename T>
void pdelete(T* ptr);
```

Destroys a typed object and returns its chunk to the owning context's reusable
queue.

Example:

```cpp
pdelete(value);
```

## Example

```cpp
#include "memory_context.hpp"

#include <cassert>
#include <iostream>
#include <string>

struct DemoObject {
    explicit DemoObject(std::string value) : value(std::move(value)) {}
    ~DemoObject() {
        std::cout << "destroying " << value << '\n';
    }

    std::string value;
};

int main() {
    using namespace memctx;

    MemoryContext* query = MemoryContextCreate("QueryContext", TopMemoryContext());
    MemoryContext* old = MemoryContextSwitchTo(query);

    void* first = palloc(9);
    auto* header = MemoryContext::headerFromPointer(first);
    assert(header->capacity == 16);

    pfree(first);

    void* second = palloc(8);
    assert(second == first);

    auto* object = pnew<DemoObject>("typed object");
    pdelete(object);

    MemoryContextSwitchTo(old);
    MemoryContextDelete(query);
}
```

## Building

### With CMake

```bash
cmake -S . -B build
cmake --build build
```

Run the example:

```bash
./build/memory_context_example
```

### Without CMake

You can compile directly with a C++17 compiler:

```bash
g++ -std=c++17 -Wall -Wextra \
    -I include \
    src/memory_context.cpp \
    examples/main.cpp \
    -o memory_context_example
```

Run:

```bash
./memory_context_example
```

## Design Notes

### Single-threaded

This implementation uses global top/current context pointers and does not guard
context operations with locks. It is intended for single-threaded use.

For a multi-threaded version, the current context should likely become
thread-local:

```cpp
thread_local MemoryContext* current_context;
```

and context mutation would need synchronization.

### Chunk Reuse Policy

The current reuse policy is simple:

```text
first available chunk where capacity >= requested aligned size
```

There are no size classes or buckets yet. This keeps the implementation easy to
read, but a production allocator would likely use segregated free lists for
faster lookup and less fragmentation.

### Destructors

Raw `palloc` chunks have no destructor.

Objects created with `pnew<T>` store a destructor function pointer in the chunk
metadata. The destructor is called when:

- `pdelete(ptr)` is called
- `MemoryContextReset(context)` resets a live object
- `MemoryContextDelete(context)` deletes a context containing a live object

### Reset vs Delete

`MemoryContextReset` keeps memory retained:

```text
live chunks -> available chunks
```

`MemoryContextDelete` returns memory to the system:

```text
chunks -> operator delete
```

This mirrors the idea that contexts can be reused across repeated work, while
deletion is the final cleanup point.

## Current Limitations

- Single-threaded only.
- No array construction helper.
- No `repalloc` equivalent yet.
- No per-context allocation limit.
- No memory statistics tree printer.
- No detection for invalid pointers passed to `pfree`.
- No detection for pointers from already-deleted contexts.
- Reuse search is linear through the available chunk queue.

## Possible Future Improvements

- Add `repalloc` support.
- Add size-class free lists.
- Add debug poisoning for released chunks.
- Add guard bytes to detect buffer overruns.
- Add context tree introspection and logging.
- Add tests with a unit test framework.
- Add thread-local current contexts.
- Add optional per-context memory limits.

#pragma once

#include <cstddef>
#include <deque>
#include <new>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace memctx {

class MemoryContext;

// Rounds a byte count up to the nearest 8-byte boundary.
constexpr std::size_t align8(std::size_t size) noexcept {
    return (size + 7U) & ~std::size_t(7U);
}

struct ChunkHeader {
    MemoryContext* context;
    std::size_t requested_size;
    std::size_t capacity;
    bool in_use;
    void (*destructor)(void*);
};

static_assert(sizeof(ChunkHeader) % 8 == 0,
              "chunk metadata must preserve 8-byte payload alignment");

class MemoryContext {
public:
    // Creates a memory context and optionally attaches it to a parent.
    MemoryContext(std::string name, MemoryContext* parent = nullptr);
    // Prevents accidental copying of context ownership state.
    MemoryContext(const MemoryContext&) = delete;
    // Prevents accidental assignment of context ownership state.
    MemoryContext& operator=(const MemoryContext&) = delete;
    // Frees child contexts and all chunks owned by this context.
    ~MemoryContext();

    // Allocates memory from this context, reusing a retained chunk when possible.
    void* allocate(std::size_t size);
    // Releases a pointer back to its owning memory context.
    void release(void* ptr);

    // Marks this context subtree's chunks as reusable without returning them to the OS.
    void reset();
    // Deletes this context object.
    void destroy();

    // Returns the context's display name.
    const std::string& name() const noexcept;
    // Returns the parent context, or nullptr for the root.
    MemoryContext* parent() const noexcept;
    // Returns the total payload capacity currently in use by this context.
    std::size_t liveBytes() const noexcept;
    // Returns the total payload capacity retained by this context.
    std::size_t retainedBytes() const noexcept;
    // Returns the number of chunks currently in use by this context.
    std::size_t liveChunks() const noexcept;
    // Returns the number of chunks retained by this context.
    std::size_t retainedChunks() const noexcept;
    // Recovers a chunk header from a user payload pointer.
    static ChunkHeader* headerFromPointer(void* ptr) noexcept;

private:
    friend MemoryContext* MemoryContextCreate(const std::string&, MemoryContext*);
    friend void MemoryContextDelete(MemoryContext*);
    friend void pfree(void* ptr);

    // Adds a child context to this context.
    void adoptChild(MemoryContext* child);
    // Removes a child context from this context.
    void removeChild(MemoryContext* child);
    // Marks a chunk as reusable inside this context.
    void releaseHeader(ChunkHeader* header);
    // Destroys and returns a chunk to the system allocator.
    void freeHeader(ChunkHeader* header) noexcept;
    // Recursively deletes children and frees every retained chunk.
    void deleteChildrenAndChunks() noexcept;

    std::string name_;
    MemoryContext* parent_;
    std::vector<MemoryContext*> children_;
    std::vector<ChunkHeader*> chunks_;
    std::deque<ChunkHeader*> available_chunks_;
};

// Returns the lazily-created root memory context.
MemoryContext* TopMemoryContext();
// Returns the context used by palloc and pnew.
MemoryContext* CurrentMemoryContext();
// Creates a new context under the provided parent or current context.
MemoryContext* MemoryContextCreate(const std::string& name,
                                   MemoryContext* parent = CurrentMemoryContext());
// Makes a context current and returns the previous current context.
MemoryContext* MemoryContextSwitchTo(MemoryContext* context);
// Resets a context subtree while keeping chunks retained for reuse.
void MemoryContextReset(MemoryContext* context);
// Deletes a context subtree and returns its chunks to the system allocator.
void MemoryContextDelete(MemoryContext* context);

// Allocates raw memory from the current context.
void* palloc(std::size_t size);
// Releases raw or typed memory back to its owning context.
void pfree(void* ptr);

template <typename T, typename... Args>
// Allocates and constructs an object inside the current context.
T* pnew(Args&&... args) {
    static_assert(!std::is_array<T>::value, "pnew does not support array types");

    void* storage = palloc(sizeof(T));
    auto* header = MemoryContext::headerFromPointer(storage);
    header->destructor = [](void* ptr) {
        static_cast<T*>(ptr)->~T();
    };

    try {
        return new (storage) T(std::forward<Args>(args)...);
    } catch (...) {
        header->destructor = nullptr;
        pfree(storage);
        throw;
    }
}

template <typename T>
// Destroys an object and releases its chunk back to the owning context.
void pdelete(T* ptr) {
    pfree(static_cast<void*>(ptr));
}

} // namespace memctx

#include "memory_context.hpp"

#include <algorithm>
#include <stdexcept>

namespace memctx {
namespace {

MemoryContext* g_top_context = nullptr;
MemoryContext* g_current_context = nullptr;

// Creates the top context on first use.
void ensureTopContext() {
    if (g_top_context == nullptr) {
        g_top_context = new MemoryContext("TopMemoryContext", nullptr);
        g_current_context = g_top_context;
    }
}

} // namespace

// Initializes a context and registers it with its parent.
MemoryContext::MemoryContext(std::string name, MemoryContext* parent)
    : name_(std::move(name)), parent_(parent) {
    if (parent_ != nullptr) {
        parent_->adoptChild(this);
    }
}

// Recursively frees all children and retained chunks before detaching.
MemoryContext::~MemoryContext() {
    deleteChildrenAndChunks();

    if (parent_ != nullptr) {
        parent_->removeChild(this);
        parent_ = nullptr;
    }
}

// Allocates an aligned payload from a reusable chunk or new system memory.
void* MemoryContext::allocate(std::size_t size) {
    const std::size_t capacity = align8(size);

    for (auto it = available_chunks_.begin(); it != available_chunks_.end(); ++it) {
        ChunkHeader* header = *it;
        if (header->capacity >= capacity) {
            available_chunks_.erase(it);
            header->requested_size = size;
            header->in_use = true;
            header->destructor = nullptr;
            return reinterpret_cast<unsigned char*>(header) + sizeof(ChunkHeader);
        }
    }

    const std::size_t total_size = sizeof(ChunkHeader) + capacity;
    auto* raw = static_cast<unsigned char*>(::operator new(total_size));
    auto* header = new (raw) ChunkHeader{this, size, capacity, true, nullptr};
    chunks_.push_back(header);
    return raw + sizeof(ChunkHeader);
}

// Returns a payload pointer to the context recorded in its metadata.
void MemoryContext::release(void* ptr) {
    if (ptr == nullptr) {
        return;
    }

    ChunkHeader* header = headerFromPointer(ptr);
    if (header->context != this) {
        header->context->releaseHeader(header);
        return;
    }

    releaseHeader(header);
}

// Resets this context subtree by marking chunks reusable.
void MemoryContext::reset() {
    for (MemoryContext* child : children_) {
        child->reset();
    }

    available_chunks_.clear();

    for (ChunkHeader* header : chunks_) {
        if (header->in_use) {
            if (header->destructor != nullptr) {
                void* payload = reinterpret_cast<unsigned char*>(header) + sizeof(ChunkHeader);
                header->destructor(payload);
                header->destructor = nullptr;
            }

            header->requested_size = 0;
            header->in_use = false;
        }

        available_chunks_.push_back(header);
    }
}

// Deletes this context through the owning API.
void MemoryContext::destroy() {
    delete this;
}

// Returns the context name.
const std::string& MemoryContext::name() const noexcept {
    return name_;
}

// Returns this context's parent pointer.
MemoryContext* MemoryContext::parent() const noexcept {
    return parent_;
}

// Sums the capacity of chunks currently marked in use.
std::size_t MemoryContext::liveBytes() const noexcept {
    std::size_t total = 0;
    for (const ChunkHeader* header : chunks_) {
        if (header->in_use) {
            total += header->capacity;
        }
    }
    return total;
}

// Sums the capacity of every chunk retained by this context.
std::size_t MemoryContext::retainedBytes() const noexcept {
    std::size_t total = 0;
    for (const ChunkHeader* header : chunks_) {
        total += header->capacity;
    }
    return total;
}

// Counts retained chunks that are not available for reuse.
std::size_t MemoryContext::liveChunks() const noexcept {
    return chunks_.size() - available_chunks_.size();
}

// Counts all chunks retained by this context.
std::size_t MemoryContext::retainedChunks() const noexcept {
    return chunks_.size();
}

// Finds the metadata header stored immediately before a payload pointer.
ChunkHeader* MemoryContext::headerFromPointer(void* ptr) noexcept {
    return reinterpret_cast<ChunkHeader*>(
        static_cast<unsigned char*>(ptr) - sizeof(ChunkHeader));
}

// Registers a child context under this context.
void MemoryContext::adoptChild(MemoryContext* child) {
    children_.push_back(child);
}

// Removes a child context from this context's child list.
void MemoryContext::removeChild(MemoryContext* child) {
    auto it = std::find(children_.begin(), children_.end(), child);
    if (it != children_.end()) {
        children_.erase(it);
    }
}

// Runs any object destructor and queues the chunk for reuse.
void MemoryContext::releaseHeader(ChunkHeader* header) {
    if (!header->in_use) {
        return;
    }

    if (header->destructor != nullptr) {
        void* payload = reinterpret_cast<unsigned char*>(header) + sizeof(ChunkHeader);
        header->destructor(payload);
        header->destructor = nullptr;
    }

    header->requested_size = 0;
    header->in_use = false;
    available_chunks_.push_back(header);
}

// Destroys metadata and returns the chunk allocation to the system.
void MemoryContext::freeHeader(ChunkHeader* header) noexcept {
    if (header->in_use && header->destructor != nullptr) {
        void* payload = reinterpret_cast<unsigned char*>(header) + sizeof(ChunkHeader);
        header->destructor(payload);
    }

    header->~ChunkHeader();
    ::operator delete(static_cast<void*>(header));
}

// Deletes child contexts and frees every chunk retained by this context.
void MemoryContext::deleteChildrenAndChunks() noexcept {
    while (!children_.empty()) {
        MemoryContext* child = children_.back();
        child->destroy();
    }

    available_chunks_.clear();

    for (ChunkHeader* header : chunks_) {
        freeHeader(header);
    }
    chunks_.clear();
}

// Returns the process-wide root context.
MemoryContext* TopMemoryContext() {
    ensureTopContext();
    return g_top_context;
}

// Returns the currently active allocation context.
MemoryContext* CurrentMemoryContext() {
    ensureTopContext();
    return g_current_context;
}

// Creates a named memory context under the given or current parent.
MemoryContext* MemoryContextCreate(const std::string& name, MemoryContext* parent) {
    ensureTopContext();
    if (parent == nullptr) {
        parent = g_current_context;
    }
    return new MemoryContext(name, parent);
}

// Switches the active allocation context and returns the previous one.
MemoryContext* MemoryContextSwitchTo(MemoryContext* context) {
    ensureTopContext();
    if (context == nullptr) {
        throw std::invalid_argument("cannot switch to a null memory context");
    }

    MemoryContext* previous = g_current_context;
    g_current_context = context;
    return previous;
}

// Resets a context subtree if the pointer is non-null.
void MemoryContextReset(MemoryContext* context) {
    if (context != nullptr) {
        context->reset();
    }
}

// Deletes a context subtree and updates global context pointers when needed.
void MemoryContextDelete(MemoryContext* context) {
    if (context == nullptr) {
        return;
    }

    if (context == g_top_context) {
        g_current_context = nullptr;
        g_top_context = nullptr;
    } else if (context == g_current_context) {
        g_current_context = context->parent() != nullptr ? context->parent() : TopMemoryContext();
    }

    context->destroy();
}

// Allocates raw memory from the current memory context.
void* palloc(std::size_t size) {
    return CurrentMemoryContext()->allocate(size);
}

// Releases memory back to the owning context recorded in the chunk header.
void pfree(void* ptr) {
    if (ptr == nullptr) {
        return;
    }

    ChunkHeader* header = MemoryContext::headerFromPointer(ptr);
    header->context->releaseHeader(header);
}

} // namespace memctx

// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Two things the original leans on that C++ does not bring along:
 *
 *  - an array of objects by their number, with gaps – `world.edges[id]` is undefined where
 *    the map is not loaded, and beyond the end of the array: `Sparse<T>`.  It owns its
 *    objects; each keeps its address for as long as it lives.
 *    Backed by a hash-paged 4096-slot directory (`unordered_map` + ordered `livePages_`
 *    index + 1-entry hot-page cache) so pan-Eurasian macro-cell global IDs up to 2^53 use
 *    < 100 KB directory overhead while preserving O(1) lookups and exact ascending iteration.
 *  - a Set that is gone through in the order things were put into it: `OrderedSet<T>`
 *    (the lanes of a network get their numbers in that order).
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <list>
#include <memory>
#include <set>
#include <unordered_map>
#include <utility>

namespace fs {

template <class T>
class Sparse {
 public:
  static constexpr size_t PAGE_SHIFT = 12;
  static constexpr size_t PAGE_SIZE = size_t{1} << PAGE_SHIFT;
  static constexpr size_t PAGE_MASK = PAGE_SIZE - 1;

  struct Page {
    std::array<std::unique_ptr<T>, PAGE_SIZE> slots{};
    size_t used = 0;
  };

  Sparse() = default;
  Sparse(const Sparse&) = delete;
  Sparse& operator=(const Sparse&) = delete;
  Sparse(Sparse&& other) noexcept
      : pages_(std::move(other.pages_)),
        livePages_(std::move(other.livePages_)),
        size_(other.size_),
        count_(other.count_),
        lastPi_(other.lastPi_),
        lastPage_(other.lastPage_) {
    other.size_ = 0;
    other.count_ = 0;
    other.lastPi_ = std::numeric_limits<uint64_t>::max();
    other.lastPage_ = nullptr;
  }
  Sparse& operator=(Sparse&& other) noexcept {
    if (this != &other) {
      pages_ = std::move(other.pages_);
      livePages_ = std::move(other.livePages_);
      size_ = other.size_;
      count_ = other.count_;
      lastPi_ = other.lastPi_;
      lastPage_ = other.lastPage_;
      other.size_ = 0;
      other.count_ = 0;
      other.lastPi_ = std::numeric_limits<uint64_t>::max();
      other.lastPage_ = nullptr;
    }
    return *this;
  }

  /** `a[i]`: the object, or null where there is none (also beyond the end) */
  T* operator[](int64_t i) const {
    if (i < 0) return nullptr;
    const uint64_t k = static_cast<uint64_t>(i);
    const uint64_t pi = k >> PAGE_SHIFT;
    if (pi == lastPi_ && lastPage_) return lastPage_->slots[static_cast<size_t>(k & PAGE_MASK)].get();
    const auto it = pages_.find(pi);
    if (it == pages_.end() || !it->second) return nullptr;
    lastPi_ = pi;
    lastPage_ = it->second.get();
    return lastPage_->slots[static_cast<size_t>(k & PAGE_MASK)].get();
  }

  /** `a.length`: one more than the highest number that was ever used (64-bit safe on WASM32) */
  uint64_t size() const { return size_; }
  /** how many objects there are (`a.filter(Boolean).length`) */
  size_t count() const { return count_; }
  /** number of currently allocated 4096-slot pages (for diagnostics and tests) */
  size_t allocatedPages() const { return pages_.size(); }
  /** approximate heap footprint in bytes (hash directory + ordered index + live pages) */
  size_t allocatedBytes() const {
    const size_t dirBytes = pages_.bucket_count() * sizeof(void*) + pages_.size() * 64u + livePages_.size() * 48u;
    return dirBytes + pages_.size() * sizeof(Page);
  }

  /** `a[i] = object`; returns it (allocates a page only for non-null entries, frees page when empty) */
  T* set(int64_t i, std::unique_ptr<T> object) {
    if (i < 0) return nullptr;
    const uint64_t k = static_cast<uint64_t>(i);
    if (k + 1 > size_) size_ = k + 1;
    const uint64_t pi = k >> PAGE_SHIFT;
    const size_t si = static_cast<size_t>(k & PAGE_MASK);
    if (!object) {
      const auto it = pages_.find(pi);
      if (it != pages_.end() && it->second) {
        Page* page = it->second.get();
        auto& slot = page->slots[si];
        if (slot) {
          slot.reset();
          count_--;
          if (--page->used == 0) {
            if (lastPi_ == pi) {
              lastPi_ = std::numeric_limits<uint64_t>::max();
              lastPage_ = nullptr;
            }
            livePages_.erase(pi);
            pages_.erase(it);
          }
        }
      }
      return nullptr;
    }
    Page* page = nullptr;
    if (pi == lastPi_ && lastPage_) {
      page = lastPage_;
    } else {
      auto& entry = pages_[pi];
      if (!entry) {
        entry = std::make_unique<Page>();
        livePages_.insert(pi);
      }
      page = entry.get();
      lastPi_ = pi;
      lastPage_ = page;
    }
    auto& slot = page->slots[si];
    if (!slot) {
      page->used++;
      count_++;
    }
    slot = std::move(object);
    return slot.get();
  }

  /** `delete a[i]`: the place is empty again; whoever still looks at the object keeps it alive with what is handed back */
  std::unique_ptr<T> take(int64_t i) {
    if (i < 0) return nullptr;
    const uint64_t k = static_cast<uint64_t>(i);
    const uint64_t pi = k >> PAGE_SHIFT;
    const auto it = pages_.find(pi);
    if (it == pages_.end() || !it->second) return nullptr;
    Page* page = it->second.get();
    const size_t si = static_cast<size_t>(k & PAGE_MASK);
    auto& slot = page->slots[si];
    if (!slot) return nullptr;
    std::unique_ptr<T> out = std::move(slot);
    count_--;
    if (--page->used == 0) {
      if (lastPi_ == pi) {
        lastPi_ = std::numeric_limits<uint64_t>::max();
        lastPage_ = nullptr;
      }
      livePages_.erase(pi);
      pages_.erase(it);
    }
    return out;
  }

  /** `for (const x of a)`: every live object in ascending index order, skipping unallocated pages and empty slots */
  class iterator {
   public:
    using iterator_category = std::forward_iterator_tag;
    using value_type = T*;
    using difference_type = std::ptrdiff_t;
    using pointer = T**;
    using reference = T*;

    iterator(const Sparse* owner, std::set<uint64_t>::const_iterator pit, size_t si)
        : owner_(owner), pit_(pit), si_(si) {
      advance();
    }
    T* operator*() const { return curPage_->slots[si_].get(); }
    iterator& operator++() {
      ++si_;
      advance();
      return *this;
    }
    iterator operator++(int) {
      iterator copy = *this;
      ++(*this);
      return copy;
    }
    bool operator!=(const iterator& o) const { return pit_ != o.pit_ || si_ != o.si_; }
    bool operator==(const iterator& o) const { return pit_ == o.pit_ && si_ == o.si_; }

   private:
    void advance() {
      if (!owner_) return;
      const auto endIt = owner_->livePages_.end();
      while (pit_ != endIt) {
        if (!curPage_) {
          const auto it = owner_->pages_.find(*pit_);
          curPage_ = (it != owner_->pages_.end()) ? it->second.get() : nullptr;
        }
        if (curPage_ && curPage_->used > 0) {
          while (si_ < PAGE_SIZE) {
            if (curPage_->slots[si_]) return;
            ++si_;
          }
        }
        ++pit_;
        si_ = 0;
        curPage_ = nullptr;
      }
    }

    const Sparse* owner_ = nullptr;
    std::set<uint64_t>::const_iterator pit_{};
    size_t si_ = 0;
    const Page* curPage_ = nullptr;
  };
  iterator begin() const { return iterator(this, livePages_.begin(), 0); }
  iterator end() const { return iterator(this, livePages_.end(), 0); }

 private:
  std::unordered_map<uint64_t, std::unique_ptr<Page>> pages_;
  std::set<uint64_t> livePages_;
  uint64_t size_ = 0;
  size_t count_ = 0;
  mutable uint64_t lastPi_ = std::numeric_limits<uint64_t>::max();
  mutable Page* lastPage_ = nullptr;
};

/** A `Set` of objects (by their address), gone through in the order they were added. */
template <class T>
class OrderedSet {
 public:
  using const_iterator = typename std::list<T*>::const_iterator;

  /** false: it was in the set already (and keeps its place) */
  bool add(T* item) {
    if (where_.count(item)) return false;
    order_.push_back(item);
    where_[item] = std::prev(order_.end());
    return true;
  }
  /** `set.delete(item)` */
  bool erase(T* item) {
    auto it = where_.find(item);
    if (it == where_.end()) return false;
    order_.erase(it->second);
    where_.erase(it);
    return true;
  }
  bool has(T* item) const { return where_.count(item) > 0; }
  size_t size() const { return order_.size(); }
  bool empty() const { return order_.empty(); }
  const_iterator begin() const { return order_.begin(); }
  const_iterator end() const { return order_.end(); }

 private:
  std::list<T*> order_;
  std::unordered_map<T*, typename std::list<T*>::iterator> where_;
};

}  // namespace fs

// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Two things the original leans on that C++ does not bring along:
 *
 *  - an array of objects by their number, with gaps – `world.edges[id]` is undefined where
 *    the map is not loaded, and beyond the end of the array: `Sparse<T>`.  It owns its
 *    objects; each keeps its address for as long as it lives.
 *  - a Set that is gone through in the order things were put into it: `OrderedSet<T>`
 *    (the lanes of a network get their numbers in that order).
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <list>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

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
      : pages_(std::move(other.pages_)), size_(other.size_), count_(other.count_), allocatedPages_(other.allocatedPages_) {
    other.size_ = 0;
    other.count_ = 0;
    other.allocatedPages_ = 0;
  }
  Sparse& operator=(Sparse&& other) noexcept {
    if (this != &other) {
      pages_ = std::move(other.pages_);
      size_ = other.size_;
      count_ = other.count_;
      allocatedPages_ = other.allocatedPages_;
      other.size_ = 0;
      other.count_ = 0;
      other.allocatedPages_ = 0;
    }
    return *this;
  }

  /** `a[i]`: the object, or null where there is none (also beyond the end) */
  T* operator[](int64_t i) const {
    if (i < 0) return nullptr;
    const size_t k = static_cast<size_t>(i);
    const size_t pi = k >> PAGE_SHIFT;
    if (pi >= pages_.size() || !pages_[pi]) return nullptr;
    return pages_[pi]->slots[k & PAGE_MASK].get();
  }

  /** `a.length`: one more than the highest number that was ever used */
  size_t size() const { return size_; }
  /** how many objects there are (`a.filter(Boolean).length`) */
  size_t count() const { return count_; }
  /** number of currently allocated 4096-slot pages (for diagnostics and tests) */
  size_t allocatedPages() const { return allocatedPages_; }
  /** approximate heap footprint in bytes (page directory plus live pages) */
  size_t allocatedBytes() const { return pages_.capacity() * sizeof(std::unique_ptr<Page>) + allocatedPages_ * sizeof(Page); }

  /** `a[i] = object`; returns it (allocates a page only for non-null entries, frees page when empty) */
  T* set(int64_t i, std::unique_ptr<T> object) {
    if (i < 0) return nullptr;
    const size_t k = static_cast<size_t>(i);
    if (k + 1 > size_) size_ = k + 1;
    const size_t pi = k >> PAGE_SHIFT;
    const size_t si = k & PAGE_MASK;
    if (!object) {
      if (pi < pages_.size() && pages_[pi]) {
        auto& slot = pages_[pi]->slots[si];
        if (slot) {
          slot.reset();
          count_--;
          if (--pages_[pi]->used == 0) {
            pages_[pi].reset();
            allocatedPages_--;
          }
        }
      }
      return nullptr;
    }
    if (pi >= pages_.size()) pages_.resize(pi + 1);
    if (!pages_[pi]) {
      pages_[pi] = std::make_unique<Page>();
      allocatedPages_++;
    }
    auto& slot = pages_[pi]->slots[si];
    if (!slot) {
      pages_[pi]->used++;
      count_++;
    }
    slot = std::move(object);
    return slot.get();
  }

  /** `delete a[i]`: the place is empty again; whoever still looks at the object keeps it alive with what is handed back */
  std::unique_ptr<T> take(int64_t i) {
    if (i < 0) return nullptr;
    const size_t k = static_cast<size_t>(i);
    const size_t pi = k >> PAGE_SHIFT;
    if (pi >= pages_.size() || !pages_[pi]) return nullptr;
    const size_t si = k & PAGE_MASK;
    auto& slot = pages_[pi]->slots[si];
    if (!slot) return nullptr;
    std::unique_ptr<T> out = std::move(slot);
    count_--;
    if (--pages_[pi]->used == 0) {
      pages_[pi].reset();
      allocatedPages_--;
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

    iterator(const std::vector<std::unique_ptr<Page>>* pages, size_t pi, size_t si) : pages_(pages), pi_(pi), si_(si) {
      advance();
    }
    T* operator*() const { return (*pages_)[pi_]->slots[si_].get(); }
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
    bool operator!=(const iterator& o) const { return pi_ != o.pi_ || si_ != o.si_; }
    bool operator==(const iterator& o) const { return pi_ == o.pi_ && si_ == o.si_; }

   private:
    void advance() {
      if (!pages_) return;
      while (pi_ < pages_->size()) {
        const Page* page = (*pages_)[pi_].get();
        if (page && page->used > 0) {
          while (si_ < PAGE_SIZE) {
            if (page->slots[si_]) return;
            ++si_;
          }
        }
        ++pi_;
        si_ = 0;
      }
    }

    const std::vector<std::unique_ptr<Page>>* pages_ = nullptr;
    size_t pi_ = 0;
    size_t si_ = 0;
  };
  iterator begin() const { return iterator(&pages_, 0, 0); }
  iterator end() const { return iterator(&pages_, pages_.size(), 0); }

 private:
  std::vector<std::unique_ptr<Page>> pages_;
  size_t size_ = 0;
  size_t count_ = 0;
  size_t allocatedPages_ = 0;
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

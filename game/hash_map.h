/*
**	Command & Conquer Generals / Zero Hour - portability layer
**	Licensed under GPL v3 (see LICENSE.md).
**
**	hash_map.h: deterministic replacements for STLport's std::hash_map /
**	std::hash_set.
**
**	Why not std::unordered_map? Its bucket growth policy and iteration order
**	differ between libc++, libstdc++ and the MSVC STL, and MSVC's std::hash<int>
**	is not the identity. The game iterates some of these maps inside the
**	lockstep simulation, so every build must iterate in the same order.
**
**	This is a chained hashtable modelled on the SGI/STLport implementation the
**	game originally shipped with: the same prime bucket counts, insertion at
**	the head of a bucket, growth when size exceeds the bucket count, and the
**	same rehash order. Iteration order therefore depends only on the sequence
**	of inserted keys and the hash function, both of which are identical on
**	every platform.
*/
#pragma once
#ifndef PORT_CONTAINERS_HASH_MAP_H
#define PORT_CONTAINERS_HASH_MAP_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iterator>
#include <type_traits>
#include <utility>
#include <vector>

namespace port {

// ------------------------------------------------------------------ hashing
/// Deterministic hash. Integers and enums hash to themselves (as STLport did);
/// C strings use STLport's __stl_hash_string; pointers hash their address.
template <typename T, typename Enable = void> struct hash;

template <typename T>
struct hash<T, typename std::enable_if<std::is_integral<T>::value || std::is_enum<T>::value>::type> {
	size_t operator()(T v) const { return (size_t)(uint32_t)v; }
};

inline size_t hash_string(const char *s)
{
	uint32_t h = 0;
	for (; *s; ++s) h = 5 * h + (unsigned char)*s;
	return (size_t)h;
}

template <> struct hash<const char *> { size_t operator()(const char *s) const { return hash_string(s); } };
template <> struct hash<char *> { size_t operator()(const char *s) const { return hash_string(s); } };

template <typename T>
struct hash<T *, typename std::enable_if<!std::is_same<typename std::remove_cv<T>::type, char>::value>::type> {
	size_t operator()(const T *p) const { return (size_t)(uintptr_t)p; }
};

namespace detail {

inline size_t next_prime(size_t n)
{
	static const unsigned long primes[] = {
		53ul, 97ul, 193ul, 389ul, 769ul, 1543ul, 3079ul, 6151ul, 12289ul, 24593ul,
		49157ul, 98317ul, 196613ul, 393241ul, 786433ul, 1572869ul, 3145739ul,
		6291469ul, 12582917ul, 25165843ul, 50331653ul, 100663319ul, 201326611ul,
		402653189ul, 805306457ul, 1610612741ul, 3221225473ul, 4294967291ul
	};
	const size_t count = sizeof(primes) / sizeof(primes[0]);
	for (size_t i = 0; i < count; ++i) if (primes[i] >= n) return primes[i];
	return primes[count - 1];
}

/// SGI-style hashtable storing Value, keyed by KeyOf(Value).
template <class Value, class Key, class Hash, class KeyOf, class Equal>
class hashtable {
	struct Node {
		Node *next;
		Value val;
		template <class... A> Node(A &&...a) : next(nullptr), val(std::forward<A>(a)...) {}
	};

public:
	typedef Key key_type;
	typedef Value value_type;
	typedef size_t size_type;
	typedef ptrdiff_t difference_type;
	typedef Hash hasher;
	typedef Equal key_equal;

	template <bool Const>
	class iter {
		friend class hashtable;
		typedef typename std::conditional<Const, const hashtable, hashtable>::type Table;
		Node *cur;
		Table *ht;
	public:
		typedef std::forward_iterator_tag iterator_category;
		typedef Value value_type;
		typedef ptrdiff_t difference_type;
		typedef typename std::conditional<Const, const Value *, Value *>::type pointer;
		typedef typename std::conditional<Const, const Value &, Value &>::type reference;

		iter() : cur(nullptr), ht(nullptr) {}
		iter(Node *n, Table *t) : cur(n), ht(t) {}
		template <bool C2, class = typename std::enable_if<Const && !C2>::type>
		iter(const iter<C2> &o) : cur(o.cur), ht(o.ht) {}
		reference operator*() const { return cur->val; }
		pointer operator->() const { return &cur->val; }
		iter &operator++()
		{
			const Node *old = cur;
			cur = cur->next;
			if (!cur) {
				size_t b = ht->bucket_of(KeyOf()(old->val));
				while (!cur && ++b < ht->buckets.size()) cur = ht->buckets[b];
			}
			return *this;
		}
		iter operator++(int) { iter t = *this; ++*this; return t; }
		template <bool C2> bool operator==(const iter<C2> &o) const { return cur == o.cur; }
		template <bool C2> bool operator!=(const iter<C2> &o) const { return cur != o.cur; }
		template <bool> friend class iter;
	};
	typedef iter<false> iterator;
	typedef iter<true> const_iterator;

	explicit hashtable(size_t n = 100, const Hash &h = Hash(), const Equal &e = Equal())
		: hash_(h), equal_(e), count_(0) { buckets.assign(next_prime(n), nullptr); }
	hashtable(const hashtable &o) : hash_(o.hash_), equal_(o.equal_), count_(0) { copy_from(o); }
	hashtable(hashtable &&o) noexcept : hash_(o.hash_), equal_(o.equal_), count_(o.count_) { buckets.swap(o.buckets); o.count_ = 0; o.buckets.assign(next_prime(100), nullptr); }
	hashtable &operator=(const hashtable &o) { if (this != &o) { clear(); hash_ = o.hash_; equal_ = o.equal_; copy_from(o); } return *this; }
	hashtable &operator=(hashtable &&o) noexcept { if (this != &o) { clear(); buckets.swap(o.buckets); count_ = o.count_; o.count_ = 0; } return *this; }
	~hashtable() { clear(); }

	size_t size() const { return count_; }
	size_t max_size() const { return (size_t)-1; }
	bool empty() const { return count_ == 0; }
	size_t bucket_count() const { return buckets.size(); }
	hasher hash_funct() const { return hash_; }
	key_equal key_eq() const { return equal_; }

	iterator begin() { for (size_t i = 0; i < buckets.size(); ++i) if (buckets[i]) return iterator(buckets[i], this); return end(); }
	iterator end() { return iterator(nullptr, this); }
	const_iterator begin() const { for (size_t i = 0; i < buckets.size(); ++i) if (buckets[i]) return const_iterator(buckets[i], this); return end(); }
	const_iterator end() const { return const_iterator(nullptr, this); }

	void swap(hashtable &o) { std::swap(hash_, o.hash_); std::swap(equal_, o.equal_); buckets.swap(o.buckets); std::swap(count_, o.count_); }

	void resize(size_t hint)
	{
		const size_t old = buckets.size();
		if (hint <= old) return;
		const size_t n = next_prime(hint);
		if (n <= old) return;
		std::vector<Node *> tmp(n, nullptr);
		for (size_t b = 0; b < old; ++b) {
			Node *first = buckets[b];
			while (first) {
				size_t nb = hash_(KeyOf()(first->val)) % n;
				buckets[b] = first->next;
				first->next = tmp[nb];
				tmp[nb] = first;
				first = buckets[b];
			}
		}
		buckets.swap(tmp);
	}

	template <class V>
	std::pair<iterator, bool> insert_unique(V &&v)
	{
		resize(count_ + 1);
		const size_t b = bucket_of(KeyOf()(v));
		for (Node *cur = buckets[b]; cur; cur = cur->next)
			if (equal_(KeyOf()(cur->val), KeyOf()(v))) return std::make_pair(iterator(cur, this), false);
		Node *n = new Node(std::forward<V>(v));
		n->next = buckets[b];
		buckets[b] = n;
		++count_;
		return std::make_pair(iterator(n, this), true);
	}

	template <class V>
	iterator insert_equal(V &&v)
	{
		resize(count_ + 1);
		const size_t b = bucket_of(KeyOf()(v));
		for (Node *cur = buckets[b]; cur; cur = cur->next) {
			if (equal_(KeyOf()(cur->val), KeyOf()(v))) {
				Node *n = new Node(std::forward<V>(v));
				n->next = cur->next;
				cur->next = n;
				++count_;
				return iterator(n, this);
			}
		}
		Node *n = new Node(std::forward<V>(v));
		n->next = buckets[b];
		buckets[b] = n;
		++count_;
		return iterator(n, this);
	}

	/// Find or insert a default-constructed value built from the key.
	template <class Make>
	Value &find_or_insert(const Key &k, Make make)
	{
		resize(count_ + 1);
		const size_t b = bucket_of(k);
		for (Node *cur = buckets[b]; cur; cur = cur->next)
			if (equal_(KeyOf()(cur->val), k)) return cur->val;
		Node *n = new Node(make());
		n->next = buckets[b];
		buckets[b] = n;
		++count_;
		return n->val;
	}

	iterator find(const Key &k)
	{
		const size_t b = bucket_of(k);
		Node *cur = buckets[b];
		while (cur && !equal_(KeyOf()(cur->val), k)) cur = cur->next;
		return iterator(cur, this);
	}
	const_iterator find(const Key &k) const
	{
		const size_t b = bucket_of(k);
		Node *cur = buckets[b];
		while (cur && !equal_(KeyOf()(cur->val), k)) cur = cur->next;
		return const_iterator(cur, this);
	}
	size_t count(const Key &k) const
	{
		const size_t b = bucket_of(k);
		size_t r = 0;
		for (Node *cur = buckets[b]; cur; cur = cur->next) if (equal_(KeyOf()(cur->val), k)) ++r;
		return r;
	}
	std::pair<iterator, iterator> equal_range(const Key &k)
	{
		iterator f = find(k);
		if (f == end()) return std::make_pair(f, f);
		iterator l = f;
		while (l != end() && equal_(KeyOf()(*l), k)) ++l;
		return std::make_pair(f, l);
	}

	size_t erase(const Key &k)
	{
		const size_t b = bucket_of(k);
		size_t erased = 0;
		Node **link = &buckets[b];
		while (*link) {
			if (equal_(KeyOf()((*link)->val), k)) {
				Node *dead = *link;
				*link = dead->next;
				delete dead;
				++erased;
				--count_;
			} else {
				link = &(*link)->next;
			}
		}
		return erased;
	}

	iterator erase(const_iterator it)
	{
		Node *p = it.cur;
		if (!p) return end();
		iterator next(p, this); ++next;
		const size_t b = bucket_of(KeyOf()(p->val));
		Node **link = &buckets[b];
		while (*link && *link != p) link = &(*link)->next;
		if (*link) { *link = p->next; delete p; --count_; }
		return next;
	}

	iterator erase(const_iterator first, const_iterator last)
	{
		while (first != last) first = erase(first);
		return iterator(const_cast<Node *>(last.cur), this);
	}

	void clear()
	{
		for (size_t i = 0; i < buckets.size(); ++i) {
			Node *cur = buckets[i];
			while (cur) { Node *n = cur->next; delete cur; cur = n; }
			buckets[i] = nullptr;
		}
		count_ = 0;
	}

private:
	size_t bucket_of(const Key &k) const { return hash_(k) % buckets.size(); }

	void copy_from(const hashtable &o)
	{
		buckets.assign(o.buckets.size(), nullptr);
		for (size_t i = 0; i < o.buckets.size(); ++i) {
			Node **tail = &buckets[i];
			for (const Node *cur = o.buckets[i]; cur; cur = cur->next) {
				*tail = new Node(cur->val);
				tail = &(*tail)->next;
			}
		}
		count_ = o.count_;
	}

	Hash hash_;
	Equal equal_;
	std::vector<Node *> buckets;
	size_t count_;
};

template <class Pair> struct select1st { const typename Pair::first_type &operator()(const Pair &p) const { return p.first; } };
template <class T> struct identity { const T &operator()(const T &v) const { return v; } };

} // namespace detail

// ------------------------------------------------------------------ hash_map
/// The allocator parameter is accepted for source compatibility and ignored.
template <class Key, class T, class Hash = port::hash<Key>, class Equal = std::equal_to<Key>, class Alloc = void>
class hash_map {
	typedef std::pair<const Key, T> pair_type;
	typedef detail::hashtable<pair_type, Key, Hash, detail::select1st<pair_type>, Equal> table;
	table ht;
public:
	typedef Key key_type;
	typedef T data_type;
	typedef T mapped_type;
	typedef pair_type value_type;
	typedef Hash hasher;
	typedef Equal key_equal;
	typedef size_t size_type;
	typedef ptrdiff_t difference_type;
	typedef value_type &reference;
	typedef const value_type &const_reference;
	typedef typename table::iterator iterator;
	typedef typename table::const_iterator const_iterator;

	hash_map() : ht(100) {}
	explicit hash_map(size_t n, const Hash &h = Hash(), const Equal &e = Equal()) : ht(n, h, e) {}
	template <class It> hash_map(It f, It l) : ht(100) { insert(f, l); }

	size_t size() const { return ht.size(); }
	size_t max_size() const { return ht.max_size(); }
	bool empty() const { return ht.empty(); }
	void swap(hash_map &o) { ht.swap(o.ht); }
	hasher hash_funct() const { return ht.hash_funct(); }
	key_equal key_eq() const { return ht.key_eq(); }

	iterator begin() { return ht.begin(); }
	iterator end() { return ht.end(); }
	const_iterator begin() const { return ht.begin(); }
	const_iterator end() const { return ht.end(); }

	std::pair<iterator, bool> insert(const value_type &v) { return ht.insert_unique(v); }
	std::pair<iterator, bool> insert(value_type &&v) { return ht.insert_unique(std::move(v)); }
	template <class P, class = typename std::enable_if<std::is_constructible<value_type, P &&>::value>::type>
	std::pair<iterator, bool> insert(P &&v) { return ht.insert_unique(value_type(std::forward<P>(v))); }
	iterator insert(const_iterator, const value_type &v) { return ht.insert_unique(v).first; }
	template <class It> void insert(It f, It l) { for (; f != l; ++f) ht.insert_unique(*f); }

	iterator find(const key_type &k) { return ht.find(k); }
	const_iterator find(const key_type &k) const { return ht.find(k); }
	size_t count(const key_type &k) const { return ht.count(k); }
	std::pair<iterator, iterator> equal_range(const key_type &k) { return ht.equal_range(k); }

	T &operator[](const key_type &k) { return ht.find_or_insert(k, [&] { return value_type(k, T()); }).second; }

	size_t erase(const key_type &k) { return ht.erase(k); }
	iterator erase(iterator it) { return ht.erase(const_iterator(it)); }
	iterator erase(const_iterator it) { return ht.erase(it); }
	iterator erase(const_iterator f, const_iterator l) { return ht.erase(f, l); }
	void clear() { ht.clear(); }

	void resize(size_t n) { ht.resize(n); }
	size_t bucket_count() const { return ht.bucket_count(); }
};

template <class Key, class Hash = port::hash<Key>, class Equal = std::equal_to<Key>, class Alloc = void>
class hash_set {
	typedef detail::hashtable<Key, Key, Hash, detail::identity<Key>, Equal> table;
	table ht;
public:
	typedef Key key_type;
	typedef Key value_type;
	typedef Hash hasher;
	typedef Equal key_equal;
	typedef size_t size_type;
	typedef typename table::const_iterator iterator;
	typedef typename table::const_iterator const_iterator;

	hash_set() : ht(100) {}
	explicit hash_set(size_t n, const Hash &h = Hash(), const Equal &e = Equal()) : ht(n, h, e) {}

	size_t size() const { return ht.size(); }
	bool empty() const { return ht.empty(); }
	void swap(hash_set &o) { ht.swap(o.ht); }
	iterator begin() const { return ht.begin(); }
	iterator end() const { return ht.end(); }
	std::pair<iterator, bool> insert(const value_type &v) { auto r = ht.insert_unique(v); return std::make_pair(iterator(r.first), r.second); }
	iterator find(const key_type &k) const { return ht.find(k); }
	size_t count(const key_type &k) const { return ht.count(k); }
	size_t erase(const key_type &k) { return ht.erase(k); }
	iterator erase(iterator it) { return ht.erase(it); }
	void clear() { ht.clear(); }
	void resize(size_t n) { ht.resize(n); }
	size_t bucket_count() const { return ht.bucket_count(); }
};

} // namespace port

#endif

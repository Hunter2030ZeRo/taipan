#pragma once

#include "ir/tir.hpp"
#include "analysis/dependencies.hpp"
#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <type_traits>

// Private snapshots are scoped to a single compiler binary. Walk aggregate
// members in declaration order, never copying pointers, padding or containers'
// native representations. A new field is included automatically or fails to
// compile if its type has no codec.
namespace taipan::snapshot {
struct Invalid {};
struct Member { template<class T> operator T() const; };

template<class T, class... Members>
consteval unsigned arity() {
    if constexpr (requires { T{Members{}..., Member{}}; })
        return arity<T, Members..., Member>();
    else return sizeof...(Members);
}

template<class T, class IO>
void record(T& value, IO& io) {
    using U = std::remove_const_t<T>;
    if constexpr (std::is_same_v<U, AstIntegerExpr>) io(value.text);
    else if constexpr (std::is_same_v<U, TirInteger>) io(value.value);
    else {
        static_assert(std::is_aggregate_v<U>);
        constexpr auto count = arity<U>();
        if constexpr (count == 1) { auto& [a] = value; io(a); }
        if constexpr (count == 2) { auto& [a, b] = value; io(a, b); }
        if constexpr (count == 3) { auto& [a, b, c] = value; io(a, b, c); }
        if constexpr (count == 4) { auto& [a, b, c, d] = value; io(a, b, c, d); }
        if constexpr (count == 5) { auto& [a, b, c, d, e] = value; io(a, b, c, d, e); }
        if constexpr (count == 6) { auto& [a, b, c, d, e, f] = value; io(a, b, c, d, e, f); }
        if constexpr (count == 7) { auto& [a, b, c, d, e, f, g] = value; io(a, b, c, d, e, f, g); }
        if constexpr (count == 8) { auto& [a, b, c, d, e, f, g, h] = value; io(a, b, c, d, e, f, g, h); }
        if constexpr (count == 9) { auto& [a, b, c, d, e, f, g, h, i] = value; io(a, b, c, d, e, f, g, h, i); }
        if constexpr (count == 10) { auto& [a, b, c, d, e, f, g, h, i, j] = value; io(a, b, c, d, e, f, g, h, i, j); }
        if constexpr (count == 11) { auto& [a, b, c, d, e, f, g, h, i, j, k] = value; io(a, b, c, d, e, f, g, h, i, j, k); }
        if constexpr (count == 12) { auto& [a, b, c, d, e, f, g, h, i, j, k, l] = value; io(a, b, c, d, e, f, g, h, i, j, k, l); }
        if constexpr (count == 13) { auto& [a, b, c, d, e, f, g, h, i, j, k, l, m] = value; io(a, b, c, d, e, f, g, h, i, j, k, l, m); }
        if constexpr (count == 14) { auto& [a, b, c, d, e, f, g, h, i, j, k, l, m, n] = value; io(a, b, c, d, e, f, g, h, i, j, k, l, m, n); }
        static_assert(count <= 14 && (count || std::is_empty_v<U>));
    }
}

// Only body snapshots use relative coordinates. Parser output uses file-local
// spans and proof/IR keys always use the current absolute positions.
struct Origin {
    std::size_t offset{};
    std::uint32_t symbol{};
};

struct Writer {
    std::string bytes;
    Origin origin{};
    bool relative_ids{};
    const OwnershipGroup* ownership{};
    std::optional<std::uint32_t> expression_base, statement_base;
    void write(Span span) { if (!ownership) (*this)(span.start - origin.offset, span.end - origin.offset); }
    void write(SymbolId id) { if (!ownership) write(id.value - origin.symbol); }
    template<class Id> void write_index(const std::vector<Id>& ids, Id id) {
        const auto found = std::ranges::lower_bound(ids, id);
        if (found == ids.end() || *found != id) throw Invalid{};
        write(static_cast<std::uint32_t>(found - ids.begin()));
    }
    void write(TypeId id) {
        if (ownership) write_index(ownership->types, id);
        else write(id.value);
    }
    void write(AstFunctionId id) {
        if (ownership) write_index(ownership->references, id);
        else write(id.value);
    }
    void write(AstExprId id) {
        if (relative_ids && !expression_base) expression_base = id.value;
        write(id.value - expression_base.value_or(0));
    }
    void write(AstStmtId id) {
        if (relative_ids && !statement_base) statement_base = id.value;
        write(id.value - statement_base.value_or(0));
    }
    template<class... T> void operator()(const T&... items) { (write(items), ...); }
    template<class T> void write(const T& v) {
        if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>)
            bytes.append(reinterpret_cast<const char*>(&v), sizeof(v));
        else record(v, *this);
    }
    void write(const std::string& v) { write(v.size()); bytes.append(v); }
    template<class T> void write(const std::optional<T>& v) {
        write(v.has_value());
        if (v) write(*v);
    }
    template<class T> void write(const std::vector<T>& v) {
        write(v.size());
        for (const T& element : v) write(element);
    }
    template<class T> void write(const std::shared_ptr<const T>& v) {
        write(bool(v));
        if (v) write(*v);
    }
    template<class T> void write(const std::set<T>& v) {
        write(v.size());
        for (const auto& item : v) write(item);
    }
    template<class K, class V> void write(const std::map<K, V>& v) {
        write(v.size());
        for (const auto& [key, value] : v) (*this)(key, value);
    }
    template<class... T> void write(const std::variant<T...>& v) {
        write(static_cast<std::uint8_t>(v.index()));
        std::visit([this](const auto& item) { write(item); }, v);
    }
};

struct Reader {
    std::string_view bytes;
    Origin origin{};
    const OwnershipGroup* ownership{};
    template<class Id> void read_index(const std::vector<Id>& ids, Id& id) {
        std::uint32_t index;
        read(index);
        if (index >= ids.size()) throw Invalid{};
        id = ids[index];
    }
    void read(TypeId& id) {
        if (ownership) read_index(ownership->types, id);
        else read(id.value);
    }
    void read(AstFunctionId& id) {
        if (ownership) read_index(ownership->references, id);
        else read(id.value);
    }
    void read(SymbolId& id) { read(id.value); id.value += origin.symbol; }
    void read(Span& span) {
        (*this)(span.start, span.end);
        span.start += origin.offset;
        span.end += origin.offset;
    }
    template<class... T> void operator()(T&... items) { (read(items), ...); }
    void finish() const { if (!bytes.empty()) throw Invalid{}; }
    template<class T> void read(T& v) {
        if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) {
            if (bytes.size() < sizeof(v)) throw Invalid{};
            if constexpr (std::is_same_v<T, bool>)
                if (bytes.front() != 0 && bytes.front() != 1) throw Invalid{};
            std::memcpy(&v, bytes.data(), sizeof(v));
            bytes.remove_prefix(sizeof(v));
        } else record(v, *this);
    }
    std::size_t length() {
        std::size_t size;
        read(size);
        if (size > bytes.size()) throw Invalid{};
        return size;
    }
    void read(std::string& v) {
        const auto size = length();
        v.assign(bytes.substr(0, size));
        bytes.remove_prefix(size);
    }
    template<class T> void read(std::optional<T>& v) {
        bool present;
        read(present);
        if (present) read(v.emplace());
        else v.reset();
    }
    template<class T> void read(std::vector<T>& v) {
        const auto size = length();
        v.reserve(size);
        for (std::size_t i = 0; i < size; ++i) {
            if constexpr (std::is_same_v<T, bool>) {
                bool item;
                read(item);
                v.push_back(item);
            } else if constexpr (std::is_same_v<T, AstExpr>) {
                read(v.emplace_back(AstExpr{AstIntegerExpr{0}, {}}));
            } else read(v.emplace_back());
        }
    }
    template<class T> void read(std::shared_ptr<const T>& v) {
        bool present;
        read(present);
        if (!present) { v.reset(); return; }
        auto item = std::make_shared<T>();
        read(*item);
        v = std::move(item);
    }
    template<class T> void read(std::set<T>& v) {
        const auto size = length();
        for (std::size_t i = 0; i < size; ++i) {
            T item{};
            read(item);
            if (!v.insert(std::move(item)).second) throw Invalid{};
        }
    }
    template<class K, class V> void read(std::map<K, V>& v) {
        const auto size = length();
        for (std::size_t i = 0; i < size; ++i) {
            K key{};
            read(key);
            auto [it, inserted] = v.try_emplace(std::move(key));
            if (!inserted) throw Invalid{};
            read(it->second);
        }
    }
    template<class... T> void read(std::variant<T...>& v) {
        std::uint8_t index;
        read(index);
        alternative<0>(v, index);
    }
    template<std::size_t I, class V> void alternative(V& v, unsigned index) {
        if constexpr (I == std::variant_size_v<V>) throw Invalid{};
        else if (index != I) alternative<I + 1>(v, index);
        else if constexpr (std::is_same_v<std::variant_alternative_t<I, V>, AstIntegerExpr>)
            read(v.template emplace<I>(0));
        else read(v.template emplace<I>());
    }
};
}

#pragma once

#include "ir/tir.hpp"
#include <map>
#include <set>

namespace taipan::managed {
bool exclusive_lock(const TypeStore& types, TypeId payload, bool writing);

using Path = std::vector<std::uint32_t>;
TypeId leaf_type(const TypeStore& types, TypeId type, const Path& path);
bool exclusive_capture(const TypeStore& types, TypeId kind);
struct Output { bool receiver{}; Path path; auto operator<=>(const Output&) const = default; };
// A parameter leaf or a symbolic production site. A static site may have
// several dynamic instances; these origins are not physical addresses.
struct Origin {
    bool input{};
    std::size_t index{};
    Path path;
    Output fresh;
    TypeId kind;
    auto operator<=>(const Origin&) const = default;
};
struct Dependency {
    bool input{};
    std::size_t parameter{};
    Path path;
    Output fresh;
    auto operator<=>(const Dependency&) const = default;
};
struct Location { std::size_t place; Path path; auto operator<=>(const Location&) const = default; };
using Origins = std::set<Origin>;
using Data = std::map<Path, Origins>;
using Owners = std::map<Path, std::set<Location>>;
using Demand = std::set<Path>;
// A call may extend an input lock's row field with a view from another
// input path. Neither descriptor addresses nor callee-local IDs escape.
struct LockBorrow {
    std::size_t lock;
    Path field;
    std::size_t source;
    Path path;
    Path lock_path{};
    auto operator<=>(const LockBorrow&) const = default;
};
// The two parameter paths must denote distinct locks only when a
// write can overlap the reader's unjoined task.
struct LockConflict {
    Location writer, reader;
    auto operator<=>(const LockConflict&) const = default;
};
// Effects on the initialized prefix of an input allocation. The operation
// is part of the contract even when two functions write the same field.
enum class StorageEffect { Reallocate, Initialize, Replace, Take, Release };
struct StorageChange {
    Location input;
    StorageEffect effect;
    auto operator<=>(const StorageChange&) const = default;
};
struct Summary {
    std::set<StorageChange> storage_changes;
    std::set<LockConflict> lock_conflicts;
    std::set<LockBorrow> lock_borrows;
    std::map<Output, std::set<Dependency>> outputs;
    std::vector<Demand> accesses, writes;
    bool operator==(const Summary&) const = default;
};
struct State {
    std::vector<Data> values;
    std::vector<Owners> owners;
    // Relative row paths per lock identity, including previously evaluated
    // operands that can be projected or returned after a call.
    std::map<Origin, Data> lock_views;
    bool operator==(const State&) const = default;
};
struct Flow { std::vector<State> incoming; std::vector<Data> values; std::vector<Owners> owners; };
struct Live { std::vector<Demand> places, values; bool operator==(const Live&) const = default; };
using Aliases = std::vector<std::set<std::size_t>>;
struct Carrier { bool value{}; std::size_t index{}; Path path; auto operator<=>(const Carrier&) const = default; };
// At a move into a lock, or the end of a borrow, these carriers may
// contain the transferred handle. A branch can leave an unrelated value
// in the same slot, so only matching identities lose cleanup responsibility.
using LockTransfers = std::map<std::size_t, std::vector<Carrier>>;
struct BoxPlan {
    // For each transfer site, group the proven aliases by payload path.
    std::map<std::size_t, std::map<Path, std::vector<Carrier>>> moves;
    std::set<Carrier> borrowed;
    std::set<std::size_t> pins;
    bool operator==(const BoxPlan&) const = default;
};
struct Certificate {
    BoxPlan boxes;
    LockTransfers lock_transfers;
    Summary summary;
    Flow flow;
    std::vector<Live> live_in;
    // Place/value leaves in ID and field order, then Task reader markers
    // and the native subset's exclusive markers, each in ValueId order.
    std::vector<Aliases> alias_in;
};
}

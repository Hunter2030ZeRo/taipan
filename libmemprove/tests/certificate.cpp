#include "analysis/memory.hpp"
#include "analysis/release.hpp"
#include "taipan/frontend.hpp"
#include "taipan/support/diagnostic.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <atomic>
#include <barrier>
#include <thread>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void check_vector_owners() {
    using namespace taipan;
    const auto front = analyze_source(R"(from alloc import Box
def copy_buffer(items: Vec[Buffer]) -> Buffer:
    return items[0]
def copy_box(items: Slice[Box[i32]]) -> Box[i32]:
    return items[0]
@no_alloc
def take_box(items: Vec[Box[i32]]) -> Box[i32]:
    return items.pop()
def replace(items: Vec[Buffer], value: Buffer) -> None:
    items[0] = value
)");
    const auto tir = lower_tir(front.ast, front.semantics);
    const auto analysis = analyze_memory(tir);
    const auto plan = plan_memory(tir, analysis);
    require(analysis.functions[0].effects.may_allocate && analysis.functions[1].effects.may_allocate
            && !analysis.functions[2].effects.may_allocate && analysis.functions[3].effects.may_allocate,
            "managed element copy and transfer effects disagree");
    require(verify_buffer_lifetimes(tir, plan) && verify_managed_identities(tir, plan),
            "managed vector operations failed certificate replay");
    // The first identity after all input owners denotes a fresh result.
    // A slice is a view and contributes no ownership slot.
    constexpr std::uint16_t fresh[] = {2, 1, 2};
    for (std::size_t i = 0; i < 3; ++i) {
        const auto& lifetime = plan.functions[i].buffer_lifetime;
        require(lifetime && lifetime->returns == std::set<BufferLifetimePlan::State>{{fresh[i]}},
                "managed vector element must have independent ownership");
    }
}

void check_folded_buffer() {
    using namespace taipan;
    const auto front = analyze_source(R"(def seed() -> Buffer:
    b: auto = Buffer(3)
    b.write(2, 255)
    return b
comptime Seed: auto = seed()
def read() -> u32:
    return Seed.read(2)
)");
    auto tir = lower_tir(front.ast, front.semantics);
    const auto plan = plan_memory(tir, analyze_memory(tir));
    require(verify_buffer_bounds(tir, plan) && plan.functions[1].buffer_bounds
            && plan.functions[1].buffer_bounds->direct.size() == 1, "folded Buffer lost its length");
    for (auto& value : tir.functions[1].values) {
        if (auto* bytes = std::get_if<TirStringLiteral>(&value.kind)) {
            require(bytes->value == std::string("\0\0\xff", 3), "folded Buffer bytes changed");
            bytes->value.pop_back();
            try { (void)analyze_memory(tir); }
            catch (const DiagnosticError& error) { if (error.kind == DiagnosticKind::Internal) return; throw; }
            throw std::runtime_error("mismatched Buffer initializer size accepted");
        }
    }
    throw std::runtime_error("missing folded Buffer bytes");
}

void check_explicit_joins() {
    using namespace taipan;
    const auto front = analyze_source(R"(from std.concurrent import Executor, Task
def read(data: Buffer) -> u32:
    return data.read(0)
def inspect(flag: bool) -> u32:
    pool: auto = Executor(mode="thread")
    a: auto = Buffer(1)
    b: auto = Buffer(1)
    first: auto = Task(read, a, executor=pool)
    second: auto = Task(read, b, executor=pool)
    result: auto = first.join()
    if flag:
        a.write(0, 7)
        return second.join()
    return result
)");
    const auto tir = lower_tir(front.ast, front.semantics);
    const auto plan = plan_memory(tir, analyze_memory(tir));
    require(verify_execution_lifetimes(tir, plan) && verify_managed_identities(tir, plan),
            "explicit join and conditional cleanup rejected");
    const auto& f = tir.functions.at(1);
    std::vector<std::size_t> joins;
    for (std::size_t i = 0; i < f.values.size(); ++i)
        if (std::holds_alternative<TirTaskJoin>(f.values[i].kind)) joins.push_back(i);
    require(joins.size() == 2, "missing explicit Task joins");
    const auto first = std::get<TirTaskJoin>(f.values[joins[0]].kind);
    const auto second = std::get<TirTaskJoin>(f.values[joins[1]].kind);
    require(first.task != second.task && f.values[joins[0]].type == tir.types.u32(), "incorrect Task result or site");
    auto broken = tir;
    auto& values = broken.functions[1].values;
    values[joins[0]].kind = TirTaskJoin{first.task, second.handle};
    require(!verify_execution_lifetimes(broken, plan), "join with mismatched Task binding accepted");
    values[joins[0]].kind = second;
    require(!verify_managed_identities(broken, plan), "join of sibling released the wrong reader");
    require(!verify_execution_lifetimes(broken, plan), "second join of consumed handle accepted");
    values[joins[0]].kind = TirTaskJoin{ValueId{static_cast<std::uint32_t>(joins[1])}, first.handle};
    require(!verify_execution_lifetimes(broken, plan), "join of non-Task value accepted");
    values[joins[0]].kind = first;
    values[joins[0]].type = tir.types.i64();
    require(!verify_execution_lifetimes(broken, plan), "mismatched Task result accepted");
}

void check_lock_scopes() {
    using namespace taipan;
    const auto front = analyze_source(R"(from std.sync import RwLock
def update(lock: RwLock[i32], flag: bool) -> i32:
    with lock.write() as n:
        if flag:
            return n
        n = n + 1
    with lock.read() as n:
        return n
)");
    const auto tir = lower_tir(front.ast, front.semantics);
    (void)plan_memory(tir, analyze_memory(tir));
    auto reject = [&](const Tir& broken) {
        try { check_lock_lifetimes(broken); }
        catch (const DiagnosticError&) { return; }
        throw std::runtime_error("invalid lock lifetime accepted");
    };
    unsigned exits = 0;
    const auto& function = tir.functions.front();
    for (const auto& block : function.blocks) for (std::size_t i = 0; i < block.instructions.size(); ++i) {
        const auto* id = std::get_if<ValueId>(&block.instructions[i]);
        if (!id) continue;
        const auto* op = std::get_if<TirBuiltinCall>(&function.values[id->value].kind);
        if (!op || op->builtin != BuiltinId::SyncUnlock) continue;
        ++exits;
        auto broken = tir;
        auto& instructions = broken.functions.front().blocks[block.id.value].instructions;
        instructions.erase(instructions.begin() + i);
        reject(broken);
        broken = tir;
        std::get<TirBuiltinCall>(broken.functions.front().values[id->value].kind).arguments[0] = *id;
        reject(broken);
    }
    require(exits == 3, "expected two write exits and one read exit");
}

void check_managed_locks() {
    using namespace taipan;
    const auto front = analyze_source(R"(from std.sync import RwLock
def test() -> u32:
    data: auto = Buffer(1)
    lock: auto = RwLock[Buffer](data)
    with lock.write() as buf:
        buf.write(0, 7)
    with lock.read() as buf:
        return buf.read(0)
)");
    const auto tir = lower_tir(front.ast, front.semantics);
    const auto plan = plan_memory(tir, analyze_memory(tir));
    const auto& memory = plan.functions.front();
    require(memory.managed_identity && memory.buffer_lifetime &&
        verify_managed_identities(tir, plan) && verify_buffer_lifetimes(tir, plan),
        "managed lock ownership not certified");
    const auto& transfers = memory.managed_identity->lock_transfers;
    require(transfers.size() == 3, "expected one move and two borrow ends");
    unsigned releases = 0;
    for (const auto& block : memory.buffer_lifetime->drops) for (const auto& drop : block) {
        require(drop.action != BufferRelease::Guarded, "unexpected dynamic check in straight-line lock lifetime");
        releases += drop.action == BufferRelease::Direct;
    }
    require(releases == 1, "payload must be destroyed only by the last lock owner");
    for (const auto& [site, aliases] : transfers) {
        require(aliases.size() == 2, "expected only the original value and binding to remain active");
        auto broken = plan;
        auto forged = std::make_shared<managed::Certificate>(*memory.managed_identity);
        forged->lock_transfers.at(site).pop_back();
        broken.functions.front().managed_identity = forged;
        require(!verify_managed_identities(tir, broken), "missing transfer alias accepted");
        require(!verify_buffer_lifetimes(tir, broken), "physical replay retained a moved allocation");
    }
    auto broken = tir;
    auto& last = broken.functions.front().values.at(transfers.rbegin()->first);
    std::get<TirBuiltinCall>(last.kind).arguments.pop_back();
    try { check_lock_lifetimes(broken); }
    catch (const DiagnosticError&) { return; }
    throw std::runtime_error("managed unlock without original borrow accepted");
}

void check_lock_borrows() {
    using namespace taipan;
    const auto front = analyze_source(R"(from std.sync import Mutex
struct View:
    data: Slice[i32]
struct Pair:
    a: Slice[i32]
    b: Slice[i32]
def save(lock: Mutex[Vec[View]], data: Slice[i32]) -> None:
    with lock.lock() as rows:
        rows.append(View(data))
def relay(pair: Pair, lock: Mutex[Vec[View]]) -> None:
    save(lock, pair.b)
struct Locks:
    left: Mutex[Vec[View]]
    right: Mutex[Vec[View]]
def forward(locks: Locks, data: Slice[i32]) -> None:
    alias: auto = locks.right
    save(alias, data)
)");
    const auto tir = lower_tir(front.ast, front.semantics);
    const auto plan = plan_memory(tir, analyze_memory(tir));
    require(verify_managed_identities(tir, plan), "valid lock borrow rejected");
    const auto& cert = *plan.functions.at(1).managed_identity;
    const managed::LockBorrow expected{1, {0}, 0, {1}};
    require(cert.summary.lock_borrows == std::set{expected}, "incorrect lock borrow substitution");
    auto reject = [&](std::set<managed::LockBorrow> loans) {
        auto broken = plan;
        auto changed = std::make_shared<managed::Certificate>(cert);
        changed->summary.lock_borrows = std::move(loans);
        broken.functions[1].managed_identity = changed;
        require(!verify_managed_identities(tir, broken), "invalid lock borrow accepted");
    };
    reject({});
    reject({{1, {0}, 0, {0}}});
    reject({expected, {1, {1}, 0, {1}}});
    reject({expected, {1, {0}, 2, {1}}});
    const auto& projected = *plan.functions.at(2).managed_identity;
    const managed::LockBorrow right{0, {0}, 1, {}, {1}};
    require(projected.summary.lock_borrows == std::set{right}, "missing projected lock path");
    auto broken = plan;
    auto changed = std::make_shared<managed::Certificate>(projected);
    changed->summary.lock_borrows = {{0, {0}, 1, {}, {0}}};
    changed->summary.writes[0].insert({0});
    broken.functions[2].managed_identity = changed;
    require(!verify_managed_identities(tir, broken), "redirected lock field accepted");
}

void check_protected_replacement() {
    using namespace taipan;
    const auto front = analyze_source(R"(from std.sync import Mutex
def run() -> i32:
    lock: auto = Mutex[Vec[i32]](Vec[i32]())
    with lock.lock() as items:
        items.append(7)
        old: auto = items[:]
        items = Vec[i32]()
        items.append(old[0] + 1)
        return items[0]
)");
    const auto tir = lower_tir(front.ast, front.semantics);
    const auto plan = plan_memory(tir, analyze_memory(tir));
    const auto& memory = plan.functions.front();
    require(memory.managed_identity && memory.buffer_lifetime && verify_managed_identities(tir, plan)
        && verify_buffer_lifetimes(tir, plan), "replacement or retained view not certified");
    unsigned direct = 0;
    for (const auto& block : memory.buffer_lifetime->drops)
        for (const auto& drop : block) direct += drop.action == BufferRelease::Direct;
    require(direct == 2, "expected a retired Vec and a final lock release");

    auto reject = [](const Tir& broken) {
        try { check_lock_lifetimes(broken); }
        catch (const DiagnosticError&) { return; }
        throw std::runtime_error("invalid replacement or slice backing accepted");
    };
    const auto& f = tir.functions.front();
    unsigned checked = 0;
    for (const auto& block : f.blocks) for (std::size_t i = 0; i < block.instructions.size(); ++i) {
        const auto* id = std::get_if<ValueId>(&block.instructions[i]);
        if (!id) continue;
        const auto& value = f.values[id->value];
        if (const auto* view = std::get_if<TirSlice>(&value.kind)) {
            auto broken = tir;
            auto& points = broken.functions.front().blocks[block.id.value].cleanups;
            const auto pos = std::ranges::find_if(points, [&](const auto& p) { return p.before_instruction > i; });
            points.insert(pos, TirCleanup{i + 1, {view->object}, {}, {}, {}});
            reject(broken);
            ++checked;
        }
        const auto* op = std::get_if<TirBuiltinCall>(&value.kind);
        if (!op || op->builtin != BuiltinId::SyncReplace) continue;
        auto broken = tir;
        std::get<TirBuiltinCall>(broken.functions.front().values[id->value].kind).arguments.front() = op->arguments.back();
        reject(broken);
        auto bad = plan;
        auto forged = std::make_shared<managed::Certificate>(*memory.managed_identity);
        require(forged->lock_transfers.erase(id->value) == 1, "missing transfer for replacement");
        bad.functions.front().managed_identity = forged;
        require(!verify_managed_identities(tir, bad), "unverified replacement transfer accepted");
        ++checked;
    }
    require(checked == 2, "expected one slice and one replacement");
}

void check_task_frame_lifetimes() {
    using namespace taipan;
    const auto front = analyze_source(R"(from std.concurrent import Task, Executor
from alloc import Box
def observe(a: Box[i32], b: Box[i32]) -> i32:
    return *a + *b
def test(flag: bool) -> None:
    pool: auto = Executor(mode="thread")
    item: auto = Box[i32](21)
    job: auto = Task(observe, item, item, executor=pool)
    item = Box[i32](7)
    if flag:
        assert(job.join() == 42)
    assert(*item == 7)
)");
    const auto tir = lower_tir(front.ast, front.semantics);
    const auto plan = plan_memory(tir, analyze_memory(tir));
    require(verify_execution_lifetimes(tir, plan) && verify_buffer_lifetimes(tir, plan)
            && plan.functions[1].buffer_lifetime, "conditional Task capture lifetime not certified");
    auto forged = plan;
    auto& lifetime = *forged.functions[1].buffer_lifetime;
    // The same allocation is in both argument slots after the parent
    // rebinds. Only the final capture releases it at the explicit join.
    // The following lexical cleanup sees either an active or a joined task.
    bool direct = false, guarded = false;
    for (auto& block : lifetime.drops) for (auto& drop : block) {
        if (drop.slot + 2 == lifetime.slots)
            require(drop.action == BufferRelease::Skip, "first duplicate capture released too early");
        if (drop.slot + 1 != lifetime.slots) continue;
        guarded |= drop.action == BufferRelease::Guarded;
        if (drop.action == BufferRelease::Direct) {
            direct = true;
            drop.action = BufferRelease::Skip;
        }
    }
    require(direct && guarded, "conditional join lost the definite or path-dependent Task release");
    require(!verify_buffer_lifetimes(tir, forged), "omitted final capture release accepted");
    forged = plan;
    bool removed = false;
    for (auto& block : forged.functions[1].buffer_lifetime->incoming)
        for (auto& state : block) if (!state.empty() && state.back()) {
            state.back() = 0;
            removed = true;
        }
    require(removed && !verify_buffer_lifetimes(tir, forged), "missing frame identity accepted at a CFG edge");
}

void check_task_borrows() {
    using namespace taipan;
    const auto captures = analyze_source(R"(from std.concurrent import Task, Executor
struct Pair:
    left: Buffer
    right: Buffer
def inspect(item: Pair) -> u32:
    return item.left.read(0)
def relay(item: Pair) -> None:
    local: auto = Executor(mode="local")
    Task(inspect, item, executor=local)
def share(pair: Pair, flag: bool) -> None:
    pool: auto = Executor(mode="thread")
    Task(relay, pair, executor=pool)
    if flag:
        pair.right.write(0, 7)
)");
    const auto shared_tir = lower_tir(captures.ast, captures.semantics);
    const auto shared_plan = plan_memory(shared_tir, analyze_memory(shared_tir));
    require(verify_execution_lifetimes(shared_tir, shared_plan)
            && verify_managed_identities(shared_tir, shared_plan), "valid nested Task borrow rejected");
    const auto& caller = shared_plan.functions.at(2);
    require(caller.buffer_lifetime && shared_plan.functions[1].buffer_lifetime &&
            verify_buffer_lifetimes(shared_tir, shared_plan), "nested Task capture not certified");
    // The task borrows both fields, even if only one is read. Neither
    // field may be freed by a borrower or a rebind of its argument slot.
    for (const auto& block : caller.buffer_lifetime->drops)
        for (const auto& drop : block)
            require(drop.action == BufferRelease::Skip, "borrowed Task argument released");
    require(shared_plan.functions[1].managed_identity->summary.accesses[0] == managed::Demand{{0}},
            "nested Task lost field demand or included a disjoint field");
    auto damaged = shared_plan;
    auto reader = std::make_shared<managed::Certificate>(*caller.managed_identity);
    bool removed = false;
    for (auto& state : reader->alias_in) {
        // One Task site. Remove only its edges, preserving the shape,
        // symmetry, reflexivity and all ordinary alias facts.
        require(!state.empty(), "missing Task alias row");
        const auto site = state.size() - 1;
        if (state[site].size() == 1) continue;
        for (std::size_t i = 0; i < site; ++i) state[i].erase(site);
        state[site] = {site};
        removed = true;
    }
    require(removed, "missing live reader across conditional CFG edge");
    damaged.functions[2].managed_identity = reader;
    require(!verify_managed_identities(shared_tir, damaged), "lost Task reader edges accepted");
    damaged = shared_plan;
    auto relay = std::make_shared<managed::Certificate>(*shared_plan.functions[1].managed_identity);
    relay->summary.accesses[0].clear();
    damaged.functions[1].managed_identity = relay;
    require(!verify_managed_identities(shared_tir, damaged), "incomplete Task read summary accepted");
    damaged = shared_plan;
    relay = std::make_shared<managed::Certificate>(*shared_plan.functions[1].managed_identity);
    relay->summary.writes[0].insert({1});
    damaged.functions[1].managed_identity = relay;
    require(!verify_managed_identities(shared_tir, damaged), "Task with a potential writer accepted");
    auto unsafe_capture = shared_tir;
    unsafe_capture.functions[1].parameter_access[0] = AccessMode::InOut;
    require(!verify_execution_lifetimes(unsafe_capture, shared_plan), "mutable Task parameter accepted on replay");
    require(!verify_buffer_lifetimes(unsafe_capture, shared_plan), "physical plan accepted a mutable Task argument");
    unsafe_capture = shared_tir;
    unsafe_capture.functions[1].parameters[0] = unsafe_capture.types.pointer_type(unsafe_capture.types.i32());
    require(!verify_execution_lifetimes(unsafe_capture, shared_plan), "invalid Task argument ABI accepted on replay");
}
}

int main() {
    try {
        using namespace taipan;
        require(has_verified_initialization_rules() == bool(MEMPROVE_EXPECT_VERIFIED_RULES),
                "incorrect build-time proof verification status");
        const auto front = analyze_source(
            "def f(flag: bool, n: i64) -> i64:\n"
            "    x: i64 = 1\n"
            "    if flag:\n"
            "        y: i64 = x\n"
            "        x = y + 2\n"
            "    while x < n:\n"
            "        x = x + 1\n"
            "    return x\n");
        const auto tir = lower_tir(front.ast, front.semantics);
        const auto analysis = analyze_memory(tir);
        // Exercise the stateless checker from independent caller threads.
        // Construct a certificate without invoking the planner's proof gate.
        MemoryPlan initial;
        for (const auto& facts : analysis.functions) {
            FunctionMemoryPlan memory;
            for (const auto& block : facts.blocks)
                memory.initialized_in.push_back(block.initialized_in);
            initial.functions.push_back(std::move(memory));
        }
        auto forged = initial;
        forged.functions[0].initialized_in.at(tir.functions[0].entry.value)[2] = true;
        std::atomic<bool> concurrent_ok{true};
        std::barrier launch(4);
        std::vector<std::thread> workers;
        for (unsigned i = 0; i < 4; ++i)
            workers.emplace_back([&] {
                launch.arrive_and_wait();
                try {
                    for (unsigned j = 0; j < 20; ++j)
                        if (!verify_initialization(tir, initial) || verify_initialization(tir, forged))
                            concurrent_ok = false;
                } catch (...) { concurrent_ok = false; }
            });
        for (auto& worker : workers) worker.join();
        require(concurrent_ok, "concurrent certificate validation failed");
        const auto plan = plan_memory(tir, analysis);
        require(verify_initialization(tir, plan), "valid CFG certificate rejected");
        require(verify_value_definitions(tir, plan), "valid value-definition certificate rejected");
        auto bad_definitions = plan;
        bad_definitions.functions[0].defined_in.at(tir.functions[0].entry.value).at(0) = true;
        require(!verify_value_definitions(tir, bad_definitions), "unjustified entry definition accepted");
        bad_definitions = plan;
        bad_definitions.functions[0].defined_in.pop_back();
        require(!verify_value_definitions(tir, bad_definitions), "missing definition row accepted");
        const auto& function = tir.functions.at(0);
        auto invalid = plan;
        auto& entry = invalid.functions[0].initialized_in.at(function.entry.value);
        entry[2] = true; // x is a non-parameter: entry cannot assert it as initialized.
        require(!verify_initialization(tir, invalid), "forged entry fact accepted");
        invalid = plan;
        invalid.functions[0].initialized_in.pop_back();
        require(!verify_initialization(tir, invalid), "truncated certificate accepted");
        invalid = plan;
        // y is initialized on only one branch. Claim it on every block.
        for (auto& facts : invalid.functions[0].initialized_in) facts[3] = true;
        invalid.functions[0].initialized_in.at(function.entry.value)[3] = false;
        require(!verify_initialization(tir, invalid), "forged join fact accepted");
        auto changed = tir;
        // Add a read of a local before its initializer, using otherwise valid TIR IDs.
        auto& f = changed.functions[0];
        const ValueId read{static_cast<std::uint32_t>(f.values.size())};
        f.values.push_back({TirRead{PlaceId{2}}, f.places[2].type, {}});
        f.blocks[f.entry.value].instructions.insert(f.blocks[f.entry.value].instructions.begin(), read);
        require(!verify_initialization(changed, plan), "uninitialized read accepted");
        changed = tir;
        auto& addressed = changed.functions[0];
        const ValueId address{static_cast<std::uint32_t>(addressed.values.size())};
        const auto ptr = changed.types.pointer_type(addressed.places[2].type);
        addressed.values.push_back({TirAddress{PlaceId{2}, {}}, ptr, {}});
        addressed.blocks[addressed.entry.value].instructions.insert(addressed.blocks[addressed.entry.value].instructions.begin(), address);
        require(!verify_initialization(changed, plan), "address of uninitialized binding accepted");
        const auto resource_front = analyze_source(
            "def resource(flag: bool) -> Buffer:\n"
            "    a: auto = Buffer(2)\n"
            "    b: auto = a\n"
            "    if flag:\n"
            "        a = Buffer(3)\n"
            "    return b\n");
        const auto resources = lower_tir(resource_front.ast, resource_front.semantics);
        const auto resource_plan = plan_memory(resources, analyze_memory(resources));
        require(verify_resource_carriers(resources, resource_plan), "valid resource certificate rejected");
        auto forged_resource = resource_plan;
        forged_resource.functions[0].resource_live_in.at(resources.functions[0].entry.value)[0] = true;
        require(!verify_resource_carriers(resources, forged_resource), "unjustified carrier entry accepted");
        forged_resource = resource_plan;
        forged_resource.functions[0].resource_live_in.pop_back();
        require(!verify_resource_carriers(resources, forged_resource), "truncated carrier certificate accepted");
        forged_resource = resource_plan;
        // The temporaries of the first assignment are not active at the join.
        const auto& resource_function = resources.functions[0];
        const auto join = std::find_if(resource_function.blocks.begin(), resource_function.blocks.end(),
            [](const TirBlock& block) { return std::holds_alternative<TirReturn>(block.terminator); });
        require(join != resource_function.blocks.end() && join->id != resource_function.entry, "missing join");
        forged_resource.functions[0].resource_live_in.at(join->id.value).at(2) = true;
        require(!verify_resource_carriers(resources, forged_resource), "unjustified join carrier accepted");
        forged_resource = resource_plan;
        forged_resource.functions[0].cleanups.front().clear();
        require(!verify_resource_carriers(resources, forged_resource), "plan omitted source cleanup metadata");
        // A cleanup schedule must preserve carriers required by later instructions.
        auto early_cleanup = resources;
        auto& entry_block = early_cleanup.functions[0].blocks[0];
        const PlaceId binding{1}; // flag is parameter 0; a is the first local.
        std::size_t after_assign = 0;
        for (std::size_t i = 0; i < entry_block.instructions.size(); ++i) {
            const auto* assign = std::get_if<TirAssign>(&entry_block.instructions[i]);
            if (assign && assign->place == binding) { after_assign = i + 1; break; }
        }
        require(after_assign != 0, "resource fixture has no binding initialization");
        entry_block.cleanups.insert(entry_block.cleanups.begin(), {after_assign, {}, {binding}});
        bool rejected = false;
        try { (void)plan_memory(early_cleanup, analyze_memory(early_cleanup)); }
        catch (const DiagnosticError& e) {
            rejected = std::string(e.what()).find("resource carrier certificate") != std::string::npos;
        }
        require(rejected, "invalid resource cleanup schedule accepted");
        const auto permission_front = analyze_source(
            "def mutate(a: Buffer) -> None:\n"
            "    a.write(0, 1)\n"
            "def f() -> None:\n"
            "    a: auto = Buffer(2)\n"
            "    b: auto = a\n"
            "    print(b.length())\n"
            "    mutate(a)\n"
            "    a.write(1, 2)\n");
        const auto permission_tir = lower_tir(permission_front.ast, permission_front.semantics);
        const auto permission_analysis = analyze_memory(permission_tir);
        require(permission_analysis.functions[0].buffer_writes_checked == 1,
                "direct write permission not recorded");
        require(permission_analysis.functions[1].buffer_writes_checked == 2,
                "callee and direct write permissions not recorded");
        const auto execution_front = analyze_source(
            "from std.concurrent import Task, Executor\n"
            "def work(n: i64) -> None:\n"
            "    print(n)\n"
            "def f(flag: bool, n: i64) -> None:\n"
            "    pool: auto = Executor(mode=\"local\")\n"
            "    for i in range(n):\n"
            "        if flag:\n"
            "            Task(work, i, executor=pool)\n"
            "            continue\n"
            "        other: auto = Executor(mode=\"local\")\n"
            "        Task(work, i, executor=other)\n");
        const auto execution_tir = lower_tir(execution_front.ast, execution_front.semantics);
        const auto execution_plan = plan_memory(execution_tir, analyze_memory(execution_tir));
        require(verify_execution_lifetimes(execution_tir, execution_plan), "valid task/executor certificate rejected");
        auto bad_execution = execution_plan;
        bad_execution.functions[1].execution_in.at(execution_tir.functions[1].entry.value).at(0) = 2;
        require(!verify_execution_lifetimes(execution_tir, bad_execution), "unjustified live executor accepted");
        bad_execution = execution_plan;
        bad_execution.functions[1].execution_in.pop_back();
        require(!verify_execution_lifetimes(execution_tir, bad_execution), "missing execution row accepted");
        bad_execution = execution_plan;
        for (auto& block : bad_execution.functions[1].cleanups)
            for (auto& point : block) point.tasks.clear();
        require(!verify_execution_lifetimes(execution_tir, bad_execution), "task join obligation lost");
        bad_execution = execution_plan;
        for (auto& block : bad_execution.functions[1].cleanups)
            for (auto& point : block) point.executors.clear();
        require(!verify_execution_lifetimes(execution_tir, bad_execution), "executor closure obligation lost");
        check_task_borrows();
        check_task_frame_lifetimes();
        check_lock_scopes();
        check_managed_locks();
        check_protected_replacement();
        check_lock_borrows();
        check_explicit_joins();
        check_vector_owners();
        check_folded_buffer();
        // Enumerate small carrier sequences independently of the guard code.
        // Exactly one release is expected for any nonempty active group only
        // when no external alias is retained.
        for (unsigned count = 0; count <= 8; ++count)
            for (unsigned bits = 0; bits < (1U << count); ++bits)
                for (bool retained : {false, true}) {
                    unsigned releases = 0;
                    for (unsigned i = 0; i < count; ++i) {
                        auto eligible = release::candidate(bool(bits & (1U << i)), true, std::logical_and<bool>{});
                        eligible = release::exclude_alias(eligible, retained, true,
                            std::logical_and<bool>{}, std::logical_not<bool>{});
                        for (unsigned j = i + 1; j < count; ++j)
                            eligible = release::exclude_alias(eligible, bool(bits & (1U << j)), true,
                                std::logical_and<bool>{}, std::logical_not<bool>{});
                        // A live but different object must not suppress release.
                        eligible = release::exclude_alias(eligible, true, false,
                            std::logical_and<bool>{}, std::logical_not<bool>{});
                        releases += eligible;
                    }
                    require(releases == unsigned(bits != 0 && !retained), "incorrect last-alias release count");
                }
        require(!release::candidate(true, false, std::logical_and<bool>{}), "non-heap carrier marked releasable");
        const auto array_front = analyze_source(
            "def f(flag: bool) -> i32:\n"
            "    a: Array[i32, 2] = [1, 2]\n"
            "    b: auto = a\n"
            "    if flag:\n"
            "        a = [3, 4]\n"
            "    return b[0] + a[0]\n");
        const auto array_tir = lower_tir(array_front.ast, array_front.semantics);
        const auto array_plan = plan_memory(array_tir, analyze_memory(array_tir));
        require(verify_array_identities(array_tir, array_plan), "valid array identity certificate rejected");
        auto bad_arrays = array_plan;
        bad_arrays.functions[0].array_identity.incoming.pop_back();
        require(!verify_array_identities(array_tir, bad_arrays), "missing array origin row accepted");
        const auto& value_origins = array_plan.functions[0].array_identity.values;
        const auto merge = std::find_if(value_origins.begin(), value_origins.end(),
            [](const auto& origins) { return origins.size() > 1; });
        require(merge != value_origins.end(), "conditional array rebind has no merged origins");
        const auto index = static_cast<std::size_t>(merge - value_origins.begin());
        bad_arrays = array_plan;
        bad_arrays.functions[0].array_backings[index] = *merge->begin();
        require(!verify_array_identities(array_tir, bad_arrays), "ambiguous array root accepted");
        bad_arrays = array_plan;
        bad_arrays.functions[0].array_identity.values[index] = {*merge->begin()};
        require(!verify_array_identities(array_tir, bad_arrays), "incomplete reaching origin set accepted");
        const auto managed_front = analyze_source(R"(from alloc import Storage
struct Box:
    data: Buffer
    def replace(self) -> Buffer:
        self.data = Buffer(2)
        return self.data
def borrow(box: Box) -> Buffer:
    return box.data
def forward(box: Box) -> Buffer:
    return borrow(box)
def touch(box: Box) -> None:
    box.data.write(0, 1)
def window(box: Box) -> Slice[u8]:
    return box.data[:]
def relay_window(box: Box) -> Slice[u8]:
    return window(box)[1:]
struct Slots:
    items: Storage[i32]
def resize(slots: Slots) -> None:
    slots.items.reallocate(4)
def fill(slots: Slots) -> None:
    resize(slots)
    slots.items.initialize(7)
def read_window() -> u8:
    data: auto = relay_window(Box(Buffer(2)))
    return data[0]
def choose(box: Box, flag: bool) -> Buffer:
    current: auto = forward(box)
    if flag:
        current = Buffer(3)
    return current
def recur(box: Box, n: i64) -> Buffer:
    if n == 0:
        return box.data
    return recur(box, n - 1)
def loop(box: Box, n: i64) -> Buffer:
    current: auto = box.data
    for i in range(n):
        current = Buffer(1)
    return current
)");
        const auto managed_tir = lower_tir(managed_front.ast, managed_front.semantics);
        const auto managed_plan = plan_memory(managed_tir, analyze_memory(managed_tir));
        require(verify_managed_identities(managed_tir, managed_plan), "valid managed identity certificate rejected");
        auto find_function = [&](std::string_view name) {
            const auto found = std::find_if(managed_tir.functions.begin(), managed_tir.functions.end(),
                [&](const auto& f) { return f.name == name; });
            require(found != managed_tir.functions.end(), "missing fixture function");
            return static_cast<std::size_t>(found - managed_tir.functions.begin());
        };
        const auto forward = find_function("forward");
        const auto& returned = managed_plan.functions[forward].managed_identity->summary.outputs.at({false, {}});
        require(returned.contains(managed::Dependency{true, 0, {0}, {}}), "forward did not preserve parameter field identity");
        const auto recur = find_function("recur");
        require(managed_plan.functions[recur].managed_identity->summary.outputs.at({false, {}})
            .contains(managed::Dependency{true, 0, {0}, {}}), "recursive return did not preserve parameter identity");
        const auto touch = find_function("touch");
        require(managed_plan.functions[touch].managed_identity->summary.writes[0].contains({0}), "missing managed write effect");
        auto incomplete_managed = managed_plan;
        auto changed_certificate = std::make_shared<managed::Certificate>(*managed_plan.functions[forward].managed_identity);
        changed_certificate->summary.outputs.clear();
        incomplete_managed.functions[forward].managed_identity = changed_certificate;
        require(!verify_managed_identities(managed_tir, incomplete_managed), "missing transitive return summary accepted");
        incomplete_managed = managed_plan;
        changed_certificate = std::make_shared<managed::Certificate>(*managed_plan.functions[forward].managed_identity);
        changed_certificate->flow.incoming.clear();
        incomplete_managed.functions[forward].managed_identity = changed_certificate;
        require(!verify_managed_identities(managed_tir, incomplete_managed), "missing managed origin facts accepted");
        incomplete_managed = managed_plan;
        changed_certificate = std::make_shared<managed::Certificate>(*managed_plan.functions[touch].managed_identity);
        changed_certificate->summary.writes[0].clear();
        incomplete_managed.functions[touch].managed_identity = changed_certificate;
        require(!verify_managed_identities(managed_tir, incomplete_managed), "missing field write summary accepted");
        const auto fill = find_function("fill");
        incomplete_managed = managed_plan;
        changed_certificate = std::make_shared<managed::Certificate>(*managed_plan.functions[fill].managed_identity);
        auto& changes = changed_certificate->summary.storage_changes;
        require(changes.contains({{0, {0}}, managed::StorageEffect::Reallocate})
            && changes.contains({{0, {0}}, managed::StorageEffect::Initialize}), "missing composed storage effects");
        changes.erase({{0, {0}}, managed::StorageEffect::Reallocate});
        incomplete_managed.functions[fill].managed_identity = changed_certificate;
        require(!verify_managed_identities(managed_tir, incomplete_managed), "missing reallocation effect accepted");
        const auto relay = find_function("relay_window");
        const auto read_window = find_function("read_window");
        require(managed_plan.functions[relay].managed_identity->summary.outputs.at({false, {}})
            .contains(managed::Dependency{true, 0, {0}, {}}), "missing transitive owner-to-view relationship");
        incomplete_managed = managed_plan;
        changed_certificate = std::make_shared<managed::Certificate>(*managed_plan.functions[relay].managed_identity);
        changed_certificate->summary.outputs.clear();
        incomplete_managed.functions[relay].managed_identity = changed_certificate;
        require(!verify_managed_identities(managed_tir, incomplete_managed), "missing view origin accepted");
        incomplete_managed = managed_plan;
        changed_certificate = std::make_shared<managed::Certificate>(*managed_plan.functions[read_window].managed_identity);
        require(!changed_certificate->boxes.pins.empty(), "temporary backing not pinned");
        changed_certificate->boxes.pins.clear();
        incomplete_managed.functions[read_window].managed_identity = changed_certificate;
        require(!verify_managed_identities(managed_tir, incomplete_managed), "unprotected temporary backing accepted");
        const auto choose = find_function("choose");
        incomplete_managed = managed_plan;
        changed_certificate = std::make_shared<managed::Certificate>(*managed_plan.functions[choose].managed_identity);
        changed_certificate->live_in.clear();
        incomplete_managed.functions[choose].managed_identity = changed_certificate;
        require(!verify_managed_identities(managed_tir, incomplete_managed), "missing managed liveness facts accepted");
        incomplete_managed = managed_plan;
        changed_certificate = std::make_shared<managed::Certificate>(*managed_plan.functions[choose].managed_identity);
        changed_certificate->alias_in.pop_back();
        incomplete_managed.functions[choose].managed_identity = changed_certificate;
        require(!verify_managed_identities(managed_tir, incomplete_managed), "missing managed alias facts accepted");
        incomplete_managed = managed_plan;
        changed_certificate = std::make_shared<managed::Certificate>(*managed_plan.functions[forward].managed_identity);
        auto owner = std::find_if(changed_certificate->flow.owners.begin(), changed_certificate->flow.owners.end(),
            [](const auto& fields) { return std::any_of(fields.begin(), fields.end(),
                [](const auto& field) { return !field.second.empty(); }); });
        require(owner != changed_certificate->flow.owners.end(), "missing owner fixture");
        owner->clear();
        incomplete_managed.functions[forward].managed_identity = changed_certificate;
        require(!verify_managed_identities(managed_tir, incomplete_managed), "missing owner fact accepted");
        const auto loop = find_function("loop");
        incomplete_managed = managed_plan;
        changed_certificate = std::make_shared<managed::Certificate>(*managed_plan.functions[loop].managed_identity);
        bool removed = false;
        for (auto& block : changed_certificate->flow.incoming) {
            for (auto& place : block.values) for (auto& [path, roots] : place) {
                (void)path;
                if (!removed && roots.size() > 1) { roots.erase(roots.begin()); removed = true; }
            }
        }
        require(removed, "loop fixture has no merged origins");
        incomplete_managed.functions[loop].managed_identity = changed_certificate;
        require(!verify_managed_identities(managed_tir, incomplete_managed), "incomplete loop origin fact accepted");
        const auto physical_front = analyze_source(R"(def local(flag: bool, n: i64) -> i64:
    a: Buffer = Buffer(1)
    b: Buffer = a
    if flag:
        a = Buffer(2)
    for i in range(n):
        temporary: Buffer = Buffer(3)
        print(temporary.length())
    return b.length() + a.length()
def borrowed(a: Buffer) -> i64:
    return a.length()
)");
        const auto physical_tir = lower_tir(physical_front.ast, physical_front.semantics);
        const auto physical_plan = plan_memory(physical_tir, analyze_memory(physical_tir));
        require(verify_buffer_lifetimes(physical_tir, physical_plan), "valid physical lifetime plan rejected");
        require(physical_plan.functions[0].buffer_lifetime.has_value(), "closed Buffer routine not certified");
        require(physical_plan.functions[1].buffer_lifetime.has_value(), "borrowed Buffer input not certified");
        for (const auto& block : physical_plan.functions[1].buffer_lifetime->drops)
            for (const auto& drop : block)
                require(drop.action == BufferRelease::Skip, "borrowed Buffer released by callee");
        const auto& physical = *physical_plan.functions[0].buffer_lifetime;
        bool direct = false, skip = false, guarded = false, joined = false;
        for (const auto& block : physical.drops)
            for (const auto& drop : block) {
                direct |= drop.action == BufferRelease::Direct;
                skip |= drop.action == BufferRelease::Skip;
                guarded |= drop.action == BufferRelease::Guarded;
            }
        for (const auto& block : physical.incoming) joined |= block.size() > 1;
        require(direct && skip && guarded && joined, "physical certificate misses release or path distinctions");
        auto invalid_physical = physical_plan;
        invalid_physical.functions[0].buffer_lifetime->incoming.pop_back();
        require(!verify_buffer_lifetimes(physical_tir, invalid_physical), "missing physical block facts accepted");
        invalid_physical = physical_plan;
        auto& first_drop = invalid_physical.functions[0].buffer_lifetime->drops.front().front();
        first_drop.action = first_drop.action == BufferRelease::Direct ? BufferRelease::Skip : BufferRelease::Direct;
        require(!verify_buffer_lifetimes(physical_tir, invalid_physical), "incorrect static release plan accepted");
        invalid_physical = physical_plan;
        for (auto& states : invalid_physical.functions[0].buffer_lifetime->incoming)
            if (states.size() > 1) { states.pop_back(); break; }
        require(!verify_buffer_lifetimes(physical_tir, invalid_physical), "incomplete physical CFG edge facts accepted");
        using Rows = std::set<BufferLifetimePlan::State>;
        const auto& forwarded = managed_plan.functions[forward].buffer_lifetime;
        require(forwarded && forwarded->returns == Rows{{1}}
                && forwarded->inputs == std::vector<managed::Location>{{0, {0}}},
                "nested getter lost its borrowed input field");
        const auto& recursive = managed_plan.functions[recur].buffer_lifetime;
        require(recursive && recursive->returns == Rows{{1}}, "recursive getter lost caller identity");
        const auto& choice = managed_plan.functions[choose].buffer_lifetime;
        require(choice && choice->returns == Rows{{1}, {2}}, "conditional ownership outcomes collapsed");
        const auto replace = find_function("Box.replace");
        const auto& replacement = managed_plan.functions[replace].buffer_lifetime;
        require(replacement && replacement->returns == Rows{{2, 2}}
                && replacement->outputs == std::vector<managed::Output>{{false, {}}, {true, {0}}},
                "result and changed receiver lost shared fresh ownership");
        auto wrong = managed_plan;
        wrong.functions[replace].buffer_lifetime->returns = Rows{{2, 3}};
        require(!verify_buffer_lifetimes(managed_tir, wrong), "split fresh ownership accepted");
        wrong = managed_plan;
        wrong.functions[choose].buffer_lifetime->returns = Rows{{2}};
        require(!verify_buffer_lifetimes(managed_tir, wrong), "missing borrowed return outcome accepted");
        wrong = managed_plan;
        wrong.functions[find_function("borrow")].buffer_lifetime.reset();
        require(!verify_buffer_lifetimes(managed_tir, wrong), "caller relied on an uncertified callee");
        wrong = managed_plan;
        wrong.functions[forward].buffer_lifetime->inputs[0].path = {1};
        require(!verify_buffer_lifetimes(managed_tir, wrong), "incorrect input field mapping accepted");
        const auto pair_front = analyze_source(R"(struct Pair:
    left: Buffer
    right: Buffer
def swapped(a: Buffer, b: Buffer) -> Pair:
    return Pair(right=a, left=b)
def shared() -> Pair:
    item: auto = Buffer(4)
    return swapped(item, item)
def rotate(n: i64) -> Pair:
    current: auto = shared()
    for i in range(n):
        current.left = Buffer(2)
    return current
def pointers() -> Buffer:
    size: i64 = 1
    unsafe:
        p: auto = &size
        return Buffer(*p)
def caller() -> Buffer:
    return pointers()
)");
        const auto pair_tir = lower_tir(pair_front.ast, pair_front.semantics);
        const auto pairs = plan_memory(pair_tir, analyze_memory(pair_tir));
        require(pairs.functions[0].buffer_lifetime && pairs.functions[0].buffer_lifetime->returns == Rows{{2, 1}},
                "keyword field ordering lost parameter identities");
        require(pairs.functions[1].buffer_lifetime && pairs.functions[1].buffer_lifetime->returns == Rows{{1, 1}},
                "two actual arguments sharing one allocation were split");
        require(pairs.functions[2].buffer_lifetime && pairs.functions[2].buffer_lifetime->returns == Rows{{1, 1}, {1, 2}},
                "loop update lost independent and shared output groups");
        require(!pairs.functions[3].buffer_lifetime && !pairs.functions[4].buffer_lifetime,
                "unsupported pointer transfer did not invalidate callers");
        auto wrong_leaf = pairs;
        wrong_leaf.functions[1].buffer_lifetime->drops.front().front().leaf = 1;
        require(!verify_buffer_lifetimes(pair_tir, wrong_leaf), "wrong physical drop field accepted");
        const auto token_front = analyze_source(R"(@resource(release)
struct Token:
    tag: i32
def release(value: Token) -> None:
    return
struct Linked:
    tag: Token
    data: Buffer
def relay(item: Linked, n: i32) -> Linked:
    if n == 0:
        return item
    return relay(item, n - 1)
def acquire() -> Linked:
    unsafe:
        return Linked(Token(12), Buffer(2))
def consume() -> None:
    item: auto = relay(acquire(), 2)
    print(item.data.length())
)");
        const auto token_tir = lower_tir(token_front.ast, token_front.semantics);
        const auto tokens = plan_memory(token_tir, analyze_memory(token_tir));
        require(tokens.functions[1].buffer_lifetime && tokens.functions[1].buffer_lifetime->returns == Rows{{1, 2}}
                && tokens.functions[2].buffer_lifetime && tokens.functions[2].buffer_lifetime->inputs.empty()
                && tokens.functions[2].buffer_lifetime->returns == Rows{{1, 2}},
                "mixed native and Buffer return layout lost");
        require(tokens.functions[3].buffer_lifetime.has_value(), "mixed field consumer not certified");
        std::size_t releases = 0;
        for (const auto& block : tokens.functions[3].buffer_lifetime->drops)
            for (const auto& field : block) releases += field.action == BufferRelease::Direct;
        require(releases == 2, "expected exactly one release per distinct owned field");
        auto cross_type = tokens;
        cross_type.functions[1].buffer_lifetime->returns.insert({1, 1});
        require(!verify_buffer_lifetimes(token_tir, cross_type), "recursive cross-type alias accepted");
        std::string wide = "def wide() -> Buffer:\n";
        for (unsigned i = 0; i < 129; ++i) wide += "    Buffer(1)\n";
        wide += "    return Buffer(1)\ndef outer() -> Buffer:\n    return wide()\n"
                "def independent() -> Buffer:\n    return Buffer(2)\n";
        const auto wide_front = analyze_source(wide);
        const auto wide_tir = lower_tir(wide_front.ast, wide_front.semantics);
        const auto limited = plan_memory(wide_tir, analyze_memory(wide_tir));
        require(!limited.functions[0].buffer_lifetime && !limited.functions[1].buffer_lifetime
                && limited.functions[2].buffer_lifetime, "analysis budget did not isolate dependent callers");
        std::cout << "memprove initialization certificate checks passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

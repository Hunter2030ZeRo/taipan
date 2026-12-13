/- Accounting for one dynamic Buffer or external resource identity. Each event
   replaces or drops one carrier. The other live aliases and the replacement
   are separate facts. No runtime reference counting is modeled. -/
namespace Memprove.BufferLifetime

def bit (b : Bool) : Nat := if b then 1 else 0

structure Event where
  old : Bool
  others : Bool
  replacement : Bool
  allocated : Bool

def before (e : Event) : Bool := e.old || e.others
def after (e : Event) : Bool := e.replacement || e.others
def release (old others replacement : Bool) : Bool :=
  old && !others && !replacement
def released (e : Event) : Bool := release e.old e.others e.replacement
def allocation (e : Event) : Bool := !before e && after e

-- The allocator creates an identity exactly when it changes from absent to
-- present. A reference copy has an already-live source; a drop creates none.
def valid (e : Event) : Prop := e.allocated = allocation e

theorem conservation (e : Event) (h : valid e) :
    bit (before e) + bit e.allocated = bit (after e) + bit (released e) := by
  rcases e with ⟨old, others, replacement, allocated⟩
  cases old <;> cases others <;> cases replacement <;> cases allocated <;>
    simp [valid, allocation, before, after, released, release, bit] at *

theorem release_requires_last {old others replacement : Bool}
    (h : release old others replacement = true) :
    old = true ∧ others = false ∧ replacement = false := by
  cases old <;> cases others <;> cases replacement <;> simp [release] at *

theorem release_means_absent (e : Event) (h : released e = true) :
    after e = false := by
  obtain ⟨_, others, replacement⟩ := release_requires_last h
  simp [after, others, replacement]

theorem copy_does_not_allocate (e : Event) (sourcePresent : e.replacement = true → before e = true)
    (h : valid e) : e.allocated = false := by
  unfold valid at h
  cases hep : e.replacement <;> cases ho : e.others
  · simp [allocation, before, after, hep, ho] at h
    exact h
  · simp [allocation, before, after, hep, ho] at h
    exact h
  · simp [allocation, sourcePresent hep] at h
    exact h
  · simp [allocation, before, after, hep, ho] at h
    exact h

inductive Trace : Bool → List Event → Bool → Prop where
  | done : Trace state [] state
  | next : valid e → Trace (after e) tail final → Trace (before e) (e :: tail) final

def allocations : List Event → Nat
  | [] => 0
  | e :: tail => bit e.allocated + allocations tail
def releases : List Event → Nat
  | [] => 0
  | e :: tail => bit (released e) + releases tail

theorem trace_balance {initial events final} (trace : Trace initial events final) :
    bit initial + allocations events = bit final + releases events := by
  induction trace with
  | done => simp [allocations, releases]
  | next valid _ ih =>
    have one := conservation _ valid
    simp only [allocations, releases]
    omega

-- Each fresh dynamically created allocation is released exactly once if
-- there are no surviving carriers on a completed closed-function path.
theorem exactly_once {events : List Event} (trace : Trace false events false)
    (once : allocations events = 1) : releases events = 1 := by
  have balanced := trace_balance trace
  simp [bit, once] at balanced
  exact balanced.symm

-- A borrow pins the caller's root even if the formal parameter is rebound.
theorem pinned_no_release {events : List Event}
    (pin : ∀ e ∈ events, e.others = true) : releases events = 0 := by
  induction events with
  | nil => rfl
  | cons e tail ih =>
    have here := pin e (by simp)
    have rest := ih (fun x hx => pin x (by simp [hx]))
    simp [releases, released, release, here, rest, bit]

-- Project each old field of an aggregate to whether it holds this identity.
-- The later siblings still pin their identity. The retained roots include
-- other slots, borrowed inputs, the whole replacement and both return channels.
def present (fields : List Bool) : Bool := fields.any id

def drain (retained : Bool) : List Bool → List Event
  | [] => []
  | old :: tail => ⟨old, retained || present tail, false, false⟩ :: drain retained tail

theorem drain_trace (retained : Bool) (fields : List Bool) :
    Trace (retained || present fields) (drain retained fields) retained := by
  induction fields with
  | nil => simp [present, drain, Trace.done]
  | cons old tail ih =>
    let e : Event := ⟨old, retained || present tail, false, false⟩
    have h : valid e := by
      simp only [valid, allocation, before, after, e]
      cases old <;> cases (retained || present tail) <;> decide
    have start : (retained || present (old :: tail)) = before e := by
      simp [present, before, e, Bool.or_left_comm]
    rw [start, drain]
    exact Trace.next h (by simpa [after, e] using ih)

theorem drain_count (retained : Bool) (fields : List Bool) :
    releases (drain retained fields) = bit (present fields && !retained) := by
  have noAlloc : allocations (drain retained fields) = 0 := by
    induction fields with
    | nil => rfl
    | cons old tail ih => simp [drain, allocations, bit, ih]
  have balance := trace_balance (drain_trace retained fields)
  rw [noAlloc] at balance
  cases retained
  · change bit (present fields) + 0 = 0 + releases (drain false fields) at balance
    rw [Nat.zero_add, Nat.add_zero] at balance
    simp only [Bool.not_false, Bool.and_true]
    exact balance.symm
  · change 1 + 0 = 1 + releases (drain true fields) at balance
    simp only [Bool.not_true, Bool.and_false]
    exact Nat.add_left_cancel balance.symm

-- The comparison supplied by a binding must reflect actual resource
-- identity. The observation may be a pointer or a typed native handle.
theorem resource_released_once {α : Type} (same : α → Bool) (aliases : α → Prop)
    (contract : ∀ leaf, same leaf = true ↔ aliases leaf) (old roots : List α) :
    releases (drain (present (roots.map same)) (old.map same)) = 1 ↔
      (∃ leaf ∈ old, aliases leaf) ∧ ¬ (∃ leaf ∈ roots, aliases leaf) := by
  have observes (xs : List α) : present (xs.map same) = true ↔ ∃ leaf ∈ xs, aliases leaf := by
    simp [present, List.any_map, Function.comp_def, contract]
  rw [drain_count, ← observes old, ← observes roots]
  cases present (old.map same) <;> cases present (roots.map same) <;> decide

-- Classify one leaf across the possible entry partitions. A mixed decision
-- leaves the existing runtime guard in place.
def staticRelease (events : List Event) : Option Bool :=
  if events.all released then some true
  else if events.any released then none
  else some false

theorem static_release_sound {events : List Event} {e : Event} {action : Bool}
    (covered : e ∈ events) (chosen : staticRelease events = some action) :
    released e = action := by
  unfold staticRelease at chosen
  split at chosen
  · next all =>
      have here := List.all_eq_true.mp all e covered
      exact here.trans (Option.some.inj chosen)
  · split at chosen
    · contradiction
    · next no =>
        have absent : released e ≠ true := fun h => no (List.any_eq_true.mpr ⟨e, covered, h⟩)
        exact (Bool.eq_false_iff.mpr absent).trans (Option.some.inj chosen)

-- A handoff preserves the same live root between adjacent frames. Receiving
-- a returned handle does not constitute a new allocation of its payload.
theorem append_trace {a b c : Bool} {left right : List Event}
    (first : Trace a left b) (second : Trace b right c) : Trace a (left ++ right) c := by
  induction first with
  | done => exact second
  | next h _ ih => exact Trace.next h (ih second)

inductive Chain : Bool → List (List Event) → Bool → Prop where
  | done : Chain state [] state
  | step : Trace a events b → Chain b tail c → Chain a (events :: tail) c

-- A candidate slot can contain a different identity on another path. The
-- compiler must cover every outside alias and compare actual identities.
def clearLockAlias (child : Nat) (candidate : Bool) (slot : Option Nat) : Option Nat :=
  if candidate = true ∧ slot = some child then none else slot

theorem lock_alias_cleared (child : Nat) (candidate : Bool) (slot : Option Nat)
    (covered : slot = some child → candidate = true) :
    clearLockAlias child candidate slot ≠ some child ∧
      (slot ≠ some child → clearLockAlias child candidate slot = slot) := by
  by_cases same : slot = some child
  · simp [clearLockAlias, same, covered same]
  · simp [clearLockAlias, same]

-- Project only the child's identity. Install the lock's pin while the
-- source is still live, then clear the source and any matching aliases.
-- A borrow can end, or a binding can be cleared, while the lock pins it.
def lockTransfer (aliases : List Bool) : List Event :=
  ⟨false, true, true, false⟩ :: drain true (true :: aliases)

theorem lock_child_once (aliases : List Bool) {borrows : List Event}
    (scope : Trace true borrows true) (pin : ∀ e ∈ borrows, e.others = true) :
    let held := lockTransfer aliases ++ borrows
    allocations held = 0 ∧ releases held = 0 ∧
      releases (⟨false, false, true, true⟩ :: (held ++ [⟨true, false, false, false⟩])) = 1 := by
  have transfer : Trace true (lockTransfer aliases) true :=
    Trace.next (e := ⟨false, true, true, false⟩) rfl (drain_trace true (true :: aliases))
  have pins (xs : List Bool) : ∀ e ∈ drain true xs, e.others = true := by
    induction xs with
    | nil => exact fun _ h => nomatch h
    | cons x xs ih =>
      intro e h
      rcases List.mem_cons.mp h with head | tail
      · subst e; rfl
      · exact ih e tail
  have held := append_trace transfer scope
  have noDrop : releases (lockTransfer aliases ++ borrows) = 0 := by
    apply pinned_no_release
    intro e mem
    rcases List.mem_append.mp mem with handoff | borrow
    · rcases List.mem_cons.mp handoff with head | tail
      · rw [head]
      · exact pins _ e tail
    · exact pin e borrow
  have last : Trace true [⟨true, false, false, false⟩] false :=
    Trace.next (e := ⟨true, false, false, false⟩) rfl Trace.done
  have closed := Trace.next (e := ⟨false, false, true, true⟩) (by rfl)
    (append_trace held last)
  have noAlloc : allocations (lockTransfer aliases ++ borrows) = 0 := by
    have balance := trace_balance held
    rw [noDrop] at balance
    exact Nat.add_left_cancel balance
  refine ⟨noAlloc, noDrop, exactly_once closed ?_⟩
  have appendLast (xs : List Event) :
      allocations (xs ++ [⟨true, false, false, false⟩]) = allocations xs := by
    induction xs with
    | nil => rfl
    | cons x xs ih => simp [allocations, ih]
  rw [allocations, appendLast, noAlloc]
  rfl

-- Project an exclusive replacement onto its two resource identities. The
-- old payload's remaining carriers (including any slice backings) are
-- drained at guard exit. The new payload follows the usual lock transfer
-- and final drop.
theorem lock_replace_once {oldId newId : Nat} (distinct : newId ≠ oldId)
    (remaining aliases : List Bool) {borrows : List Event}
    (scope : Trace true borrows true) (pin : ∀ e ∈ borrows, e.others = true) :
    let replace : Event := ⟨true, present remaining, decide (newId = oldId), false⟩
    let retired := replace :: drain false remaining
    let held := lockTransfer aliases ++ borrows
    Trace true retired false ∧ released replace = !(present remaining) ∧
      releases retired = 1 ∧ allocations held = 0 ∧ releases held = 0 ∧
      releases (⟨false, false, true, true⟩ :: (held ++ [⟨true, false, false, false⟩])) = 1 := by
  dsimp only
  rw [decide_eq_false distinct]
  refine ⟨?_, ?_, ?_, lock_child_once aliases scope pin⟩
  · exact Trace.next (e := ⟨true, present remaining, false, false⟩) rfl
      (by simpa [after] using drain_trace false remaining)
  · simp [released, release]
  · rw [releases, drain_count]
    cases present remaining <;> rfl

theorem chain_trace {a b frames} (chain : Chain a frames b) : Trace a frames.flatten b := by
  induction chain with
  | done => exact Trace.done
  | step segment _ ih => exact append_trace segment ih

theorem fresh_return_once {callee callers}
    (made : Trace false callee true) (fresh : allocations callee = 1)
    (handed : Chain true callers false) (noReallocation : allocations callers.flatten = 0) :
    releases callee = 0 ∧ releases callers.flatten = 1 := by
  have source := trace_balance made
  have destination := trace_balance (chain_trace handed)
  change 0 + allocations callee = 1 + releases callee at source
  change 1 + allocations callers.flatten = 0 + releases callers.flatten at destination
  rw [fresh, Nat.zero_add] at source
  rw [noReallocation, Nat.add_zero, Nat.zero_add] at destination
  exact ⟨Nat.add_left_cancel (show 1 + releases callee = 1 + 0 from source.symm),
         destination.symm⟩

-- An injective relabeling of active identities preserves equality and thus
-- the Boolean alias observations used by the native partition abstraction.
theorem relabel_same {f : Nat → Nat} (injective : ∀ a b, f a = f b → a = b)
    (a b : Option Nat) : Option.map f a = Option.map f b ↔ a = b := by
  cases a <;> cases b <;> simp
  constructor
  · exact injective _ _
  · intro eq; rw [eq]

def rulesHeader : String :=
  let facts := [false, true]
  let str (b : Bool) := if b then "1" else "0"
  let row (old others : Bool) := "    {" ++ String.intercalate ", "
    (facts.map fun replacement => str (release old others replacement)) ++ "},\n"
  let rows := facts.flatMap fun old => facts.map fun others => row old others
  "// Generated from proof/BufferLifetime.lean; do not edit by hand.\n" ++
  "#pragma once\n\nnamespace taipan::buffer_lifetime_rules {\n" ++
  "inline constexpr bool release[4][2] = {\n" ++ String.join rows ++ "};\n}\n"

#print axioms conservation
#print axioms release_requires_last
#print axioms release_means_absent
#print axioms copy_does_not_allocate
#print axioms trace_balance
#print axioms exactly_once
#print axioms pinned_no_release
#print axioms drain_trace
#print axioms drain_count
#print axioms resource_released_once
#print axioms static_release_sound
#print axioms append_trace
#print axioms lock_alias_cleared
#print axioms lock_child_once
#print axioms lock_replace_once
#print axioms chain_trace
#print axioms fresh_return_once
#print axioms relabel_same
end Memprove.BufferLifetime

def main (args : List String) : IO Unit :=
  match args with
  | [path] => IO.FS.writeFile path Memprove.BufferLifetime.rulesHeader
  | _ => throw (IO.userError "expected one Buffer lifetime rules output path")

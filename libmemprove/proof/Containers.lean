-- One native identity at a time. "local" includes a detached pop result.
-- A replacement retires the old identity and inserts a different local one.
namespace Memprove.Containers

def transfer (borrowed live duplicate : Bool) : Bool :=
  !(borrowed || live || duplicate)

def edit (live aliases : Bool) : Bool := !(live && aliases)

def escapes (input slice : Bool) : Bool := input && slice

-- An ordinary result can also borrow caller-owned out-of-line storage.
-- Persisting views in caller-owned locks still uses the stricter escapes.
def returnsView (input forwarded storage : Bool) : Bool :=
  input && (forwarded || storage)

def selected (known same : Bool) : Bool := !known || same

theorem transfer_iff {borrowed live duplicate : Bool} :
    transfer borrowed live duplicate = true ↔
    borrowed = false ∧ live = false ∧ duplicate = false := by
  simp [transfer, and_assoc]

-- An allocation consists of an initialized prefix and spare capacity.
-- Only the prefix is visible to indexing and destruction. A take retires
-- the final slot, transferring its value without destroying it.
namespace Storage
structure Prefix where
  len : Nat
  cap : Nat

inductive Change where
  | resize (n : Nat) | initialize | take | release

def step (s : Prefix) : Change → Option Prefix
  | .resize n => if s.len ≤ n then some ⟨s.len, n⟩ else none
  | .initialize => if s.len < s.cap then some ⟨s.len + 1, s.cap⟩ else none
  | .take => if 0 < s.len then some ⟨s.len - 1, s.cap⟩ else none
  | .release => some ⟨0, 0⟩

theorem preserves {s t : Prefix} {op : Change} (valid : s.len ≤ s.cap)
    (ok : step s op = some t) : t.len ≤ t.cap := by
  cases op with
  | release => simp [step] at ok; subst t; simp
  | _ =>
    simp [step] at ok
    obtain ⟨h, rfl⟩ := ok
    simp
    omega

theorem init_only_next {s t : Prefix} (ok : step s .initialize = some t) (i : Nat) :
    i < t.len ↔ i < s.len ∨ i = s.len := by
  simp [step] at ok
  obtain ⟨h, rfl⟩ := ok
  simp
  omega

theorem take_removes_last {s t : Prefix} (ok : step s .take = some t) :
    t.len + 1 = s.len ∧ t.cap = s.cap := by
  simp [step] at ok
  obtain ⟨h, rfl⟩ := ok
  simp
  omega

theorem release_idempotent (s : Prefix) :
    (step s .release).bind (fun t => step t .release) = some ⟨0, 0⟩ := rfl
end Storage

inductive Owner where
  | binding | vector | released

inductive Op where
  | insert (borrowed live duplicate : Bool)
  | read | endRead | pop | replace | destroy | dropBinding

structure State where
  owner : Owner
  readers : Nat
  releases : Nat

def step : State → Op → Option State
  | ⟨.binding, 0, n⟩, .insert b l d =>
    if transfer b l d then some ⟨.vector, 0, n⟩ else none
  | ⟨.vector, k, n⟩, .read => some ⟨.vector, k+1, n⟩
  | ⟨.vector, k+1, n⟩, .endRead => some ⟨.vector, k, n⟩
  | ⟨.vector, k, n⟩, .pop =>
    if edit (k != 0) true then some ⟨.binding, 0, n⟩ else none
  | ⟨.vector, k, n⟩, .replace | ⟨.vector, k, n⟩, .destroy =>
    if edit (k != 0) true then some ⟨.released, 0, n+1⟩ else none
  | ⟨.binding, 0, n⟩, .dropBinding => some ⟨.released, 0, n+1⟩
  | _, _ => none

def valid : State → Prop
  | ⟨.binding, k, n⟩ => k = 0 ∧ n = 0
  | ⟨.vector, _, n⟩ => n = 0
  | ⟨.released, k, n⟩ => k = 0 ∧ n = 1

theorem preserves {s t : State} {op : Op} (hs : valid s)
    (h : step s op = some t) : valid t := by
  obtain ⟨o, k, n⟩ := s
  cases o <;> cases k <;> cases op <;> simp [step, edit, valid] at hs h
  all_goals try replace h := h.2
  all_goals subst t; simp_all [valid]

theorem borrowed_stays_owned {t : State} {op : Op} {k n : Nat}
    (h : step ⟨.vector, k+1, n⟩ op = some t) :
    t.owner = .vector ∧ t.releases = n := by
  cases op <;> simp [step, edit] at h <;> subst t <;> simp

def run : State → List Op → Option State
  | s, [] => some s
  | s, op :: ops => (step s op).bind fun t => run t ops

theorem trace_valid {s t : State} (ops : List Op)
    (hs : valid s) (h : run s ops = some t) : valid t := by
  induction ops generalizing s with
  | nil => simp [run] at h; exact h ▸ hs
  | cons op ops ih =>
    cases hu : step s op with
    | none => simp [run, hu] at h
    | some u => exact ih (preserves hs hu) (by simpa [run, hu] using h)

theorem released_once {ops : List Op} {k n : Nat}
    (h : run ⟨.binding, 0, 0⟩ ops = some ⟨.released, k, n⟩) : n = 1 :=
  (show k = 0 ∧ n = 1 from trace_valid ops (by simp [valid]) h).2

-- For one Slice field, the summary overapproximates the actual backing
-- at every index. Replacing an unknown row never kills a previous origin.
abbrev Origins := Nat → Prop
def covers (rows summary : Origins) := ∀ x, rows x → summary x
def join (a b : Origins) : Origins := fun x => a x ∨ b x

theorem weak_update {old added next a b : Origins}
    (ha : covers old a) (hb : covers added b)
    (effect : covers next (join old added)) : covers next (join a b) := by
  intro x hx
  exact (effect x hx).elim (fun h => Or.inl (ha x h)) (fun h => Or.inr (hb x h))

theorem returned_view_has_backing {actual summary : Origins} {input forwarded storage : Nat → Bool}
    (hc : covers actual summary)
    (ok : ∀ x, summary x → returnsView (input x) (forwarded x) (storage x) = true)
    {x : Nat} (read : actual x) :
    input x = true ∧ (forwarded x = true ∨ storage x = true) := by
  simpa [returnsView] using ok x (hc x read)

theorem return_backed_by_caller {rows summary : Origins} {input slice : Nat → Bool}
    (hc : covers rows summary) (ok : ∀ x, summary x → escapes (input x) (slice x) = true)
    {x : Nat} (read : rows x) : input x = true ∧ slice x = true := by
  simpa [escapes] using ok x (hc x read)

-- A successful array store changes precisely the selected index. If the
-- compiler cannot resolve it, both origins must be represented.
theorem array_update {known same actual : Bool} (sound : known = true → same = actual) :
    (actual = true → selected known same = true) ∧
    (actual = false → selected known (!same) = true) := by
  cases known <;> cases same <;> cases actual <;> simp_all [selected]

-- An outer slot owns the inner vector handle, not a second copy of
-- its descendants. A path is a sequence of nested owning slots.
def descend : List Nat → List Nat → List Nat
  | [], leaf => leaf
  | x :: xs, leaf => x :: descend xs leaf

theorem nested_unique (path : List Nat) {a b : List Nat}
    (h : descend path a = descend path b) : a = b := by
  induction path with
  | nil => exact h
  | cons x xs ih => exact ih (List.cons.inj h).2

-- Count owners and completed releases of an arbitrary native identity.
-- Moving the child changes its path. Replacing a nonempty slot additionally
-- retires the displaced subtree. The counts can describe any nesting depth.
structure Forest where
  source : Nat
  slot : Nat
  elsewhere : Nat
  retired : Nat

def accounted (s : Forest) := s.source + s.slot + s.elsewhere + s.retired = 1

def store (s : Forest) : Forest :=
  ⟨0, s.source, s.elsewhere, s.retired + s.slot⟩

def detach (s : Forest) : Forest :=
  ⟨s.source + s.slot, 0, s.elsewhere, s.retired⟩

theorem store_preserves {s : Forest} (h : accounted s) :
    accounted (store s) ∧ (s.slot = 1 → (store s).retired = 1 ∧ (store s).slot = 0) := by
  simp [accounted, store] at *
  omega

theorem detach_preserves {s : Forest} (h : accounted s) :
    accounted (detach s) ∧ (detach s).retired = s.retired := by
  simp [accounted, detach] at *
  omega

-- A row or sub-slice can only select a subset of its source backings.
theorem projection_covers {outer inner actual summary : Origins}
    (rows : covers outer summary) (index : covers inner outer)
    (slice : covers actual inner) : covers actual summary :=
  fun x hx => rows x (index x (slice x hx))

-- Each bit denotes overlap with the queried leaf, not the task as a whole.
-- The compiler tracks each task separately until an explicit or scope join.
def access (exclusive shared writing : Bool) : Bool :=
  !exclusive && !(shared && writing)

def conflicts (active native : Bool) : Bool := active && native

theorem exclusive_blocks (shared writing : Bool) :
    access (conflicts true true) shared writing = false := rfl

theorem shared_read_only {writing : Bool} :
    access (conflicts true false) true writing = true ↔ writing = false := by
  cases writing <;> decide

def allowed (active : List Bool) (writing : Bool) : Bool :=
  access (active.any id) (!active.isEmpty) writing

theorem join_preserves_exclusion (left right : List Bool) (joined writing : Bool)
    (pending : true ∈ left ++ right) :
    allowed (left ++ joined :: right) writing = false ∧
    allowed (left ++ right) writing = false := by
  have before : true ∈ left ++ joined :: right := by
    simp only [List.mem_append, List.mem_cons] at *
    exact pending.imp_right Or.inr
  have blocked (xs : List Bool) (h : true ∈ xs) : allowed xs writing = false := by
    have a : xs.any id = true := List.any_eq_true.mpr ⟨true, h, rfl⟩
    simp [allowed, access, a]
  exact ⟨blocked _ before, blocked _ pending⟩

theorem last_join_restores (writing : Bool) : allowed [] writing = true := rfl

-- The mode requested by the program controls write permission. The
-- physical lock must additionally serialize reads of opaque handles.
def exclusiveLock (native writing : Bool) := native || writing
def guardExit (protectedLoan live : Bool) := !(protectedLoan && live)

theorem compatible_reads {native a b : Bool}
    (shared : exclusiveLock native a = false ∧ exclusiveLock native b = false) :
    native = false ∧ a = false ∧ b = false := by
  simp [exclusiveLock] at shared
  exact ⟨shared.1.1, shared.1.2, shared.2.2⟩

theorem unlock_no_loan {protectedLoan live : Bool}
    (exit : guardExit protectedLoan live = true) (held : protectedLoan = true) :
    live = false := by
  simpa [guardExit, held] using exit

-- One slot represents a Box or a synchronized payload. Acquiring a
-- reference does not detach it. Detach is reserved for a last-use move.
inductive Action where
  | share | release | take

def wrapped (s : Forest) (loans : Nat) : Action → Option (Forest × Nat)
  | .share => some (s, loans + 1)
  | .release => if loans = 0 then none else some (s, loans - 1)
  | .take => if guardExit true (loans != 0) then some (detach s, 0) else none

theorem wrapper_preserves {s t : Forest} {n k : Nat} {op : Action}
    (ha : accounted s) (h : wrapped s n op = some (t, k)) :
    accounted t ∧ t.retired = s.retired ∧ (n ≠ 0 → t = s) := by
  cases op <;> cases n <;> simp [wrapped, guardExit] at h
  all_goals obtain ⟨rfl, rfl⟩ := h
  all_goals simp [ha, (detach_preserves ha).1, (detach_preserves ha).2]

theorem lock_update_backing {old added next a b : Origins}
    (ha : covers old a) (hb : covers added b)
    (effect : covers next (join old added)) {x : Nat} (used : next x)
    {alive : Origins} (valid : covers (join a b) alive) : alive x :=
  valid x (weak_update ha hb effect x used)

-- For one destination lock field, a summary is a set of formal paths.
-- Each call substitutes the possible origins of its actual arguments.
-- Origin IDs may themselves designate caller parameters at the next level.
structure InputPath where
  parameter : Nat
  fields : List Nat

def instantiate {α β : Type} (env : α → β → Prop) (deps : α → Prop) : β → Prop :=
  fun b => ∃ a, deps a ∧ env a b

theorem relay_composes (outer : InputPath → Origins)
    (inner : InputPath → InputPath → Prop) (deps : InputPath → Prop) (x : Nat) :
    instantiate outer (instantiate inner deps) x ↔
      instantiate (fun p => instantiate outer (inner p)) deps x := by
  constructor
  · rintro ⟨q, ⟨p, hp, hpq⟩, hqx⟩
    exact ⟨p, hp, q, hpq, hqx⟩
  · rintro ⟨p, hp, q, hpq, hqx⟩
    exact ⟨q, ⟨p, hp, hpq⟩, hqx⟩

-- A conditional store may leave every previous row in place. Neither
-- an overapproximate call environment nor extra summaries lose coverage.
theorem call_update_covers {old next prior : Origins}
    {actual approx : InputPath → Origins} {used declared : InputPath → Prop}
    (before : covers old prior) (env : ∀ p, covers (actual p) (approx p))
    (summary : ∀ p, used p → declared p)
    (effect : covers next (join old (instantiate actual used))) :
    covers next (join prior (instantiate approx declared)) := by
  apply weak_update before _ effect
  rintro x ⟨p, hp, hx⟩
  exact ⟨p, summary p hp, env p x hx⟩

theorem no_local_writeback {actual : InputPath → Origins}
    {deps : InputPath → Prop} {input slice : Nat → Bool}
    (checked : ∀ p, deps p → ∀ x, actual p x → escapes (input x) (slice x) = true)
    {x : Nat} (stored : instantiate actual deps x) :
    input x = true ∧ slice x = true := by
  obtain ⟨p, hp, hx⟩ := stored
  simpa [escapes] using checked p hp x hx

-- If a live field still uses the backing, the generated edit rule must
-- reject mutation, even when the dependency arrived via a helper.
theorem live_call_loan_blocks_edit {next prior : Origins}
    {env : InputPath → Origins} {deps : InputPath → Prop} {overlap : Nat → Bool}
    (hc : covers next (join prior (instantiate env deps)))
    (sound : ∀ x, join prior (instantiate env deps) x → overlap x = true)
    {x : Nat} (used : next x) : edit true (overlap x) = false := by
  simp [edit, sound x (hc x used)]

-- Lock fields are paths to handles. Different paths may evaluate to
-- the same handle, so row loans belong to identities, not to bindings.
abbrev RowPath := List Nat
abbrev HeapViews := Nat → RowPath → Origins

def extendLock (old : HeapViews) (owners : Origins) (field : RowPath)
    (added : Origins) : HeapViews :=
  fun h f x => old h f x ∨ (owners h ∧ f = field ∧ added x)

theorem alias_update_covers {actual approx : HeapViews}
    {handles : InputPath → Nat} {dst alias : InputPath} {owners extra added : Origins}
    {field : RowPath}
    (before : ∀ h f, covers (actual h f) (approx h f))
    (same : handles alias = handles dst) (tracked : owners (handles dst))
    (sources : covers added extra) :
    covers (join (actual (handles alias) field) added)
      (extendLock approx owners field extra (handles alias) field) := by
  intro x hx
  rcases hx with old | fresh
  · exact Or.inl (before _ _ _ old)
  · exact Or.inr ⟨same.symm ▸ tracked, rfl, sources x fresh⟩

theorem separate_field_unchanged (old : HeapViews) (owners added : Origins)
    (h : Nat) (field other : RowPath) (untouched : ¬owners h ∨ other ≠ field) :
    extendLock old owners field added h other = old h other := by
  funext x
  apply propext
  constructor
  · rintro (prev | ⟨member, equal, _⟩)
    · exact prev
    · exact False.elim (untouched.elim (fun no => no member) (fun ne => ne equal))
  · exact Or.inl

-- Retaining a descriptor for cleanup does not imply a logical read.
def trackView (cleanup reads : Bool) := cleanup || reads

theorem logical_capture (reads : Bool) :
    trackView false reads = reads ∧ trackView true reads = true := by
  cases reads <;> decide

-- A pending reader and a writer become a constraint on the caller's
-- actual handles. A joined or unrelated reader imposes no restriction.
def lockConflict (pending reads same : Bool) := pending && trackView false reads && same

theorem lock_conflict_iff (pending reads same : Bool) :
    lockConflict pending reads same = true ↔
      pending = true ∧ reads = true ∧ same = true := by
  simp [lockConflict, trackView, and_assoc]

theorem relay_conflict {actual : InputPath → Nat} {forward : InputPath → InputPath}
    {w r : InputPath} (same : actual (forward w) = actual (forward r)) :
    lockConflict true true (decide ((actual ∘ forward) w = (actual ∘ forward) r)) = true := by
  simp [Function.comp, same, lockConflict, trackView]

def header : String :=
  let bits := [false, true]
  let pair (f : Bool → Bool → Bool) :=
    "{" ++ String.intercalate ", " (bits.map fun a =>
      "{" ++ String.intercalate ", " (bits.map fun b => if f a b then "1" else "0") ++ "}") ++ "}"
  let table (name : String) (f : Bool → Bool → Bool) :=
    "inline constexpr bool " ++ name ++ "[2][2] = " ++ pair f ++ ";\n"
  "// Generated from proof/Containers.lean; do not edit by hand.\n#pragma once\n\n" ++
  "namespace taipan::container_rules {\n" ++
  "inline constexpr bool transfer[2][2][2] = {" ++ pair (transfer false) ++ ", " ++
    pair (transfer true) ++ "};\n" ++
  "inline constexpr bool access[2][2][2] = {" ++ pair (access false) ++ ", " ++
    pair (access true) ++ "};\n" ++
  "inline constexpr bool returns_view[2][2][2] = {" ++ pair (returnsView false) ++ ", " ++
    pair (returnsView true) ++ "};\n" ++
  table "track_view" trackView ++
  table "exclusive_lock" exclusiveLock ++ table "guard_exit" guardExit ++
  table "edit" edit ++ table "escapes" escapes ++ table "selected" selected ++ "}\n"

#print axioms alias_update_covers
#print axioms separate_field_unchanged
#print axioms logical_capture
#print axioms lock_conflict_iff
#print axioms relay_conflict
#print axioms relay_composes
#print axioms call_update_covers
#print axioms no_local_writeback
#print axioms live_call_loan_blocks_edit
#print axioms compatible_reads
#print axioms unlock_no_loan
#print axioms wrapper_preserves
#print axioms lock_update_backing
#print axioms store_preserves
#print axioms detach_preserves
#print axioms nested_unique
#print axioms projection_covers
#print axioms exclusive_blocks
#print axioms shared_read_only
#print axioms join_preserves_exclusion
#print axioms last_join_restores
#print axioms transfer_iff
#print axioms borrowed_stays_owned
#print axioms released_once
#print axioms weak_update
#print axioms Storage.preserves
#print axioms Storage.init_only_next
#print axioms Storage.take_removes_last
#print axioms Storage.release_idempotent
#print axioms returned_view_has_backing
#print axioms return_backed_by_caller
#print axioms array_update
end Memprove.Containers

def main (args : List String) : IO Unit :=
  match args with
  | [path] => IO.FS.writeFile path Memprove.Containers.header
  | _ => throw (IO.userError "expected the container rules header path")

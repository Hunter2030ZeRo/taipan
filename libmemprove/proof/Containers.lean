-- One native identity at a time. "local" includes a detached pop result.
-- A replacement retires the old identity and inserts a different local one.
namespace Memprove.Containers

def transfer (borrowed live duplicate : Bool) : Bool :=
  !(borrowed || live || duplicate)

def edit (live aliases : Bool) : Bool := !(live && aliases)

def escapes (input slice : Bool) : Bool := input && slice

def selected (known same : Bool) : Bool := !known || same

theorem transfer_iff {borrowed live duplicate : Bool} :
    transfer borrowed live duplicate = true ↔
    borrowed = false ∧ live = false ∧ duplicate = false := by
  simp [transfer, and_assoc]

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
  table "exclusive_lock" exclusiveLock ++ table "guard_exit" guardExit ++
  table "edit" edit ++ table "escapes" escapes ++ table "selected" selected ++ "}\n"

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
#print axioms return_backed_by_caller
#print axioms array_update
end Memprove.Containers

def main (args : List String) : IO Unit :=
  match args with
  | [path] => IO.FS.writeFile path Memprove.Containers.header
  | _ => throw (IO.userError "expected the container rules header path")

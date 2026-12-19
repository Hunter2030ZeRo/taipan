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
  table "edit" edit ++ table "escapes" escapes ++ table "selected" selected ++ "}\n"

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

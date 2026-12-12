/- Compile-time permission model for one logical storage object. Readers are
   symbolic proof facts; no reference counting is prescribed at runtime. -/
namespace Memprove.Permission

inductive State where
  | dead | idle | reading (additionalReaders : Nat) | writing
  deriving Repr, DecidableEq

inductive Event where
  | allocate | read | endRead | write | endWrite | release
  deriving Repr, DecidableEq

def step : State → Event → Option State
  | .dead, .allocate => some .idle
  | .idle, .read => some (.reading 0)
  | .reading n, .read => some (.reading (n + 1))
  | .reading 0, .endRead => some .idle
  | .reading (n + 1), .endRead => some (.reading n)
  | .idle, .write => some .writing
  | .writing, .endWrite => some .idle
  | .idle, .release => some .dead
  | _, _ => none

inductive ValidStep : State → Event → State → Prop where
  | allocate : ValidStep .dead .allocate .idle
  | readFirst : ValidStep .idle .read (.reading 0)
  | readMore : ValidStep (.reading n) .read (.reading (n + 1))
  | endReadLast : ValidStep (.reading 0) .endRead .idle
  | endReadMore : ValidStep (.reading (n + 1)) .endRead (.reading n)
  | write : ValidStep .idle .write .writing
  | endWrite : ValidStep .writing .endWrite .idle
  | release : ValidStep .idle .release .dead

theorem step_sound {s event next} (h : step s event = some next) :
    ValidStep s event next := by
  cases s <;> cases event <;> simp [step] at h
  all_goals try (subst next; constructor)
  rename_i n
  cases n <;> simp [step] at h
  all_goals subst next; constructor

def run : State → List Event → Option State
  | s, [] => some s
  | s, e :: tail => (step s e).bind (fun next => run next tail)

inductive ValidTrace : State → List Event → State → Prop where
  | done : ValidTrace s [] s
  | next : ValidStep s e middle → ValidTrace middle tail last →
      ValidTrace s (e :: tail) last

theorem run_sound {s events last} (h : run s events = some last) :
    ValidTrace s events last := by
  induction events generalizing s with
  | nil =>
    simp [run] at h
    subst last
    exact .done
  | cons event tail ih =>
    cases hs : step s event with
    | none => simp [run, hs] at h
    | some middle =>
      exact .next (step_sound hs) (ih (by simpa [run, hs] using h))

-- Mutation is exclusive; storage can only be released without active access.
theorem write_requires_idle {s next} (h : step s .write = some next) :
    s = .idle := by
  cases step_sound h
  rfl

theorem release_requires_idle {s next} (h : step s .release = some next) :
    s = .idle := by
  cases step_sound h
  rfl

def storageCount : State → Nat
  | .dead => 0
  | _ => 1

-- Acquiring read permission never duplicates logical storage.
theorem read_preserves_storage {s next} (h : step s .read = some next) :
    storageCount next = storageCount s := by
  cases step_sound h <;> rfl

-- The native Buffer pass obtains these two conservative facts from its
-- alias and liveness analysis. A read-only binding itself prevents a write,
-- even if no other carrier is live. The object is assumed allocated.
def accessState (readonly overlaps : Bool) : State :=
  if readonly || overlaps then .reading 0 else .idle

def permitsWrite (readonly overlaps : Bool) : Bool :=
  (step (accessState readonly overlaps) .write).isSome

theorem write_permission_sound {readonly overlaps}
    (h : permitsWrite readonly overlaps = true) :
    readonly = false ∧ overlaps = false ∧
      step (accessState readonly overlaps) .write = some .writing := by
  cases readonly <;> cases overlaps <;> simp [permitsWrite, accessState, step] at *

theorem write_permission_complete :
    permitsWrite false false = true := rfl

def rulesHeader : String :=
  let facts := [false, true]
  let row (readonly : Bool) :=
    "    {" ++ String.intercalate ", " (facts.map fun overlaps =>
      if permitsWrite readonly overlaps then "1" else "0") ++ "},\n"
  "// Generated from proof/Permissions.lean; do not edit by hand.\n" ++
  "#pragma once\n\nnamespace taipan::permission_rules {\n" ++
  "inline constexpr bool writes[2][2] = {\n" ++ String.join (facts.map row) ++ "};\n}\n"

example : run .dead [.allocate, .read, .read, .endRead, .endRead,
    .write, .endWrite, .release] = some .dead := by decide
example : run .dead [.allocate, .read, .write] = none := by decide
example : run .dead [.allocate, .read, .release] = none := by decide

#print axioms run_sound
#print axioms write_requires_idle
#print axioms release_requires_idle
#print axioms read_preserves_storage
#print axioms write_permission_sound
#print axioms write_permission_complete
end Memprove.Permission

def main (args : List String) : IO Unit :=
  match args with
  | [path] => IO.FS.writeFile path Memprove.Permission.rulesHeader
  | _ => throw (IO.userError "expected one destination for the permission rules header")

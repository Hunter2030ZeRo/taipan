/- One static Task/Executor creation site has at most one live dynamic
   instance. A mask conservatively represents the actual active state. -/
namespace Memprove.Execution

inductive Op where
  | start | use | finish | quiet | join
  deriving DecidableEq

def step : Bool → Op → Option Bool
  | false, .start => some true
  | true, .use => some true
  | true, .join => some false
  | _, .finish => some false
  | false, .quiet => some false
  | _, _ => none

inductive Mask where
  | invalid | inactive | active | either
  deriving DecidableEq

def covers : Mask → Bool → Bool
  | .invalid, _ => false
  | .inactive, b => !b
  | .active, b => b
  | .either, _ => true

def advance : Mask → Op → Mask
  | .inactive, .start => .active
  | .active, .use => .active
  | .active, .join => .inactive
  | .inactive, .quiet => .inactive
  | .invalid, _ => .invalid
  | _, .finish => .inactive
  | _, _ => .invalid

def included (a b : Mask) : Bool :=
  (!covers a false || covers b false) && (!covers a true || covers b true)

theorem advance_sound {m op actual}
    (valid : advance m op ≠ .invalid) (known : covers m actual = true) :
    ∃ next, step actual op = some next ∧ covers (advance m op) next = true := by
  cases m <;> cases op <;> cases actual <;>
    simp [advance, step, covers] at *

theorem included_sound {a b actual}
    (edge : included a b = true) (known : covers a actual = true) :
    covers b actual = true := by
  cases a <;> cases b <;> cases actual <;> simp [included, covers] at *

inductive SafeTrace : Bool → List Op → Bool → Prop where
  | done : SafeTrace s [] s
  | next : step s op = some middle → SafeTrace middle tail last →
      SafeTrace s (op :: tail) last

def run : Mask → List Op → Mask
  | m, [] => m
  | m, op :: tail => run (advance m op) tail

theorem run_invalid (ops : List Op) : run .invalid ops = .invalid := by
  induction ops with
  | nil => rfl
  | cons op tail ih => simpa [run, advance] using ih

theorem run_sound {m actual ops} (valid : run m ops ≠ .invalid)
    (known : covers m actual = true) :
    ∃ last, SafeTrace actual ops last ∧ covers (run m ops) last = true := by
  induction ops generalizing m actual with
  | nil => exact ⟨actual, .done, known⟩
  | cons op tail ih =>
    have active : advance m op ≠ .invalid := by
      intro h
      exact valid (by simp [run, h, run_invalid])
    obtain ⟨next, stepOK, nextKnown⟩ := advance_sound active known
    obtain ⟨last, trace, finalKnown⟩ := ih (by simpa [run] using valid) nextKnown
    exact ⟨last, .next stepOK trace, by simpa [run] using finalKnown⟩

structure Summary where
  entry : Mask
  ops : List Op

def checkPath : Mask → List Summary → Bool
  | _, [] => true
  | incoming, b :: tail =>
      included incoming b.entry && decide (run b.entry b.ops ≠ .invalid) &&
      checkPath (run b.entry b.ops) tail

inductive SafePath : Bool → List Summary → Prop where
  | done : SafePath s []
  | next : SafeTrace s b.ops middle → SafePath middle tail → SafePath s (b :: tail)

theorem path_sound {incoming actual path} (ok : checkPath incoming path = true)
    (known : covers incoming actual = true) : SafePath actual path := by
  induction path generalizing incoming actual with
  | nil => exact .done
  | cons b tail ih =>
    simp only [checkPath, Bool.and_eq_true, decide_eq_true_eq] at ok
    obtain ⟨middle, trace, covered⟩ := run_sound ok.1.2 (included_sound ok.1.1 known)
    exact .next trace (ih ok.2 covered)

theorem start_requires_inactive {s next} (h : step s .start = some next) :
    s = false := by cases s <;> simp [step] at *

theorem quiet_requires_inactive {s next} (h : step s .quiet = some next) :
    s = false := by cases s <;> simp [step] at *

theorem use_requires_active {s next} (h : step s .use = some next) :
    s = true := by cases s <;> simp [step] at *

-- An explicit join consumes a live handle. Lexical finish remains valid
-- on both the explicit and implicit paths of a conditional join.
theorem join_consumes {s next} (h : step s .join = some next) :
    s = true ∧ next = false := by cases s <;> simp [step] at * <;> exact h

theorem no_double_join {s next} (h : step s .join = some next) :
    step next .join = none ∧ step next .finish = some false := by
  rw [(join_consumes h).2]
  exact ⟨rfl, rfl⟩

example : advance .either .join = .invalid := rfl
example : advance .either .finish = .inactive := rfl

def code : Mask → Nat
  | .invalid => 0 | .inactive => 1 | .active => 2 | .either => 3

def rulesHeader : String :=
  let masks := [Mask.invalid, .inactive, .active, .either]
  let ops := [Op.start, .use, .finish, .quiet, .join]
  let row (values : List Nat) := "    {" ++ String.intercalate ", " (values.map toString) ++ "},\n"
  let transitions := masks.map fun m => row (ops.map fun op => code (advance m op))
  let edges := masks.map fun a => row (masks.map fun b => if included a b then 1 else 0)
  "// Generated from proof/Execution.lean; do not edit by hand.\n" ++
  "#pragma once\n\nnamespace taipan::execution_rules {\n" ++
  "inline constexpr unsigned char transitions[4][5] = {\n" ++ String.join transitions ++ "};\n" ++
  "inline constexpr bool included[4][4] = {\n" ++ String.join edges ++ "};\n}\n"

#print axioms run_sound
#print axioms included_sound
#print axioms path_sound
#print axioms start_requires_inactive
#print axioms quiet_requires_inactive
#print axioms use_requires_active
#print axioms join_consumes
#print axioms no_double_join

end Memprove.Execution

def main (args : List String) : IO Unit :=
  match args with
  | [path] => IO.FS.writeFile path Memprove.Execution.rulesHeader
  | _ => throw (IO.userError "expected one execution rules output path")

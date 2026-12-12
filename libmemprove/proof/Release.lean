/- Release decisions for a single logical storage identity. This is an
   abstract carrier model, not a proof of pointer equality or LLVM lowering. -/
namespace Memprove.Release

def candidate (active heap : Bool) : Bool := active && heap
def retain (guard active same : Bool) : Bool := guard && !(active && same)

def guard (active heap : Bool) (others : List (Bool × Bool)) : Bool :=
  others.foldl (fun eligible other => retain eligible other.1 other.2) (candidate active heap)

theorem fold_guard (eligible : Bool) (others : List (Bool × Bool)) :
    others.foldl (fun g other => retain g other.1 other.2) eligible =
      (eligible && !(others.any fun other => other.1 && other.2)) := by
  induction others generalizing eligible with
  | nil => simp
  | cons other tail ih =>
    rcases other with ⟨a, s⟩
    rw [List.foldl_cons, ih]
    simp only [List.any_cons, retain]
    cases eligible <;> cases a <;> cases s <;> simp

theorem guard_exact (active heap : Bool) (others : List (Bool × Bool)) :
    guard active heap others =
      (active && heap && !(others.any fun other => other.1 && other.2)) := by
  simp [guard, fold_guard, candidate]

theorem never_release_retained {active heap others}
    (h : (others.any fun other : Bool × Bool => other.1 && other.2) = true) :
    guard active heap others = false := by
  simp [guard_exact, h]

-- All elements denote one heap identity. True means an active carrier. The
-- backend discards them one at a time; earlier discarded carriers are inactive,
-- later carriers and the retained external aliases still prevent release.
def releases (retained : Bool) : List Bool → Nat
  | [] => 0
  | a :: tail =>
      (if guard a true ((retained, true) :: tail.map (fun b => (b, true))) then 1 else 0) +
      releases retained tail

theorem releases_exact (retained : Bool) (carriers : List Bool) :
    releases retained carriers =
      (if !retained && carriers.any id then 1 else 0) := by
  induction carriers with
  | nil => simp [releases]
  | cons a tail ih =>
    simp only [releases, ih, guard_exact, List.any_cons, List.any_map, Function.comp_def,
      Bool.and_true, id_eq]
    cases retained <;> cases a <;> simp
    all_goals split <;> simp_all

theorem last_alias_released_once {carriers : List Bool}
    (h : carriers.any id = true) : releases false carriers = 1 := by
  simp [releases_exact, h]

theorem retained_alias_never_released (carriers : List Bool) :
    releases true carriers = 0 := by simp [releases_exact]

-- The C++ implementation of the two primitive guard operations must match
-- these finite truth tables. The compiler uses the same operations on LLVM
-- Boolean values, rather than executing Lean or adding runtime code.
def rulesHeader : String :=
  let facts := [false, true]
  let b (v : Bool) := if v then "1" else "0"
  let row (values : List String) := "    {" ++ String.intercalate ", " values ++ "},\n"
  let candidates := facts.map fun a => row (facts.map fun h => b (candidate a h))
  let retains := facts.flatMap fun g => facts.map fun a =>
    row (facts.map fun s => b (retain g a s))
  "// Generated from proof/Release.lean; do not edit by hand.\n" ++
  "#pragma once\n\nnamespace taipan::release_rules {\n" ++
  "inline constexpr bool candidates[2][2] = {\n" ++ String.join candidates ++ "};\n" ++
  "inline constexpr bool retains[4][2] = {\n" ++ String.join retains ++ "};\n}\n"

#print axioms guard_exact
#print axioms never_release_retained
#print axioms releases_exact
#print axioms last_alias_released_once
#print axioms retained_alias_never_released
end Memprove.Release

def main (args : List String) : IO Unit :=
  match args with
  | [path] => IO.FS.writeFile path Memprove.Release.rulesHeader
  | _ => throw (IO.userError "expected one release rules output path")

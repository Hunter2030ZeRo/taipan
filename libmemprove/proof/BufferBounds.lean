/- Inclusive intervals over mathematical integers. The native checker must
   supply sound facts for each TIR operand. This model checks the access
   decision given those facts, independently of allocation and alias safety. -/
namespace Memprove.BufferBounds

structure Interval where
  lo : Int
  hi : Int

def covers (a : Interval) (x : Int) : Prop := a.lo ≤ x ∧ x ≤ a.hi

def merge (a b : Interval) : Interval := ⟨min a.lo b.lo, max a.hi b.hi⟩

theorem merge_covers {a b : Interval} {x : Int} (h : covers a x ∨ covers b x) :
    covers (merge a b) x := by
  simp only [merge, covers] at *
  omega

-- Widening may replace either endpoint by a bound of the operand's type.
def widen (old next domain : Interval) : Interval :=
  ⟨if next.lo < old.lo then domain.lo else old.lo,
   if old.hi < next.hi then domain.hi else old.hi⟩

theorem widen_covers {old next domain : Interval} {x : Int}
    (typed : covers domain x) (h : covers old x ∨ covers next x) :
    covers (widen old next domain) x := by
  simp only [widen, covers] at *
  split <;> split <;> omega

-- Guard refinement intersects an operand with the bounds implied by the
-- branch. An empty intersection cannot contain a concrete execution.
def narrow (a guard : Interval) : Interval := ⟨max a.lo guard.lo, min a.hi guard.hi⟩

theorem narrow_covers {a guard : Interval} {x : Int}
    (known : covers a x) (taken : covers guard x) : covers (narrow a guard) x := by
  simp only [narrow, covers] at *
  omega

theorem less_covers {a b : Interval} {x y : Int}
    (left : covers a x) (right : covers b y) (taken : x < y) :
    covers (narrow a ⟨a.lo, b.hi - 1⟩) x ∧ covers (narrow b ⟨a.lo + 1, b.hi⟩) y := by
  refine ⟨narrow_covers left ?_, narrow_covers right ?_⟩ <;>
    simp only [covers] at * <;> omega

def direct (nonnegative below write fits : Bool) : Bool :=
  nonnegative && below && (!write || fits)

def authorize (index length byte : Interval) (write : Bool) : Bool :=
  direct (decide (0 ≤ index.lo)) (decide (index.hi < length.lo))
    write (decide (0 ≤ byte.lo ∧ byte.hi ≤ 255))

-- The byte operand is needed only for a store. A read with unknown byte
-- facts can skip the bounds check if every possible index is in range.
theorem direct_sound {index length byte : Interval} {i n v : Int} {write : Bool}
    (hi : covers index i) (hn : covers length n) (hv : write = true → covers byte v)
    (accepted : authorize index length byte write = true) :
    0 ≤ i ∧ i < n ∧ (write = true → 0 ≤ v ∧ v ≤ 255) := by
  cases write <;> simp [authorize, direct, covers] at * <;> omega

def rulesHeader : String :=
  let facts := [false, true]
  let bit (b : Bool) := if b then "1" else "0"
  let row (nonnegative below write : Bool) := "{" ++ String.intercalate ", "
    (facts.map fun fits => bit (direct nonnegative below write fits)) ++ "}"
  let pair (nonnegative below : Bool) := "{" ++ String.intercalate ", "
    (facts.map (row nonnegative below)) ++ "}"
  let rows := facts.map fun nonnegative => "    {" ++ String.intercalate ", "
    (facts.map (pair nonnegative)) ++ "},\n"
  "// Generated from proof/BufferBounds.lean; do not edit by hand.\n" ++
  "#pragma once\n\nnamespace taipan::buffer_bounds_rules {\n" ++
  "// [nonnegative index][below length][write][byte fits]\n" ++
  "inline constexpr bool direct[2][2][2][2] = {\n" ++ String.join rows ++ "};\n}\n"

#print axioms merge_covers
#print axioms widen_covers
#print axioms narrow_covers
#print axioms less_covers
#print axioms direct_sound
end Memprove.BufferBounds

def main (args : List String) : IO Unit :=
  match args with
  | [path] => IO.FS.writeFile path Memprove.BufferBounds.rulesHeader
  | _ => throw (IO.userError "expected one Buffer bounds rules output path")

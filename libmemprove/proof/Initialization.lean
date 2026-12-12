/- An abstract initialization and carrier availability model. A drop
   invalidates one carrier, not the shared storage or any other carrier. -/
namespace Memprove

inductive Op where
  | read | write | drop | invalid
  deriving Repr, DecidableEq

inductive SafeTrace : Bool → List Op → Bool → Prop where
  | done (s) : SafeTrace s [] s
  | read : SafeTrace true tail last → SafeTrace true (.read :: tail) last
  | write : SafeTrace true tail last →
      SafeTrace s (.write :: tail) last
  | drop : SafeTrace false tail last →
      SafeTrace s (.drop :: tail) last

def run : Bool → List Op → Option Bool
  | s, [] => some s
  | true, .read :: tail => run true tail
  | _, .write :: tail => run true tail
  | _, .drop :: tail => run false tail
  | _, _ => none

def implies (known actual : Bool) : Bool := !known || actual

def checkTrace (entry exit : Bool) (ops : List Op) : Bool :=
  match run entry ops with
  | some last => implies exit last
  | none => false

theorem run_sound {entry ops last}
    (h : run entry ops = some last) : SafeTrace entry ops last := by
  induction ops generalizing entry with
  | nil =>
    simp [run] at h
    subst last
    exact .done entry
  | cons op tail ih =>
    cases op with
    | read =>
      cases entry with
      | false => simp [run] at h
      | true => exact .read (ih h)
    | write =>
      have written : run true tail = some last := by
        cases entry <;> simpa [run] using h
      exact .write (ih written)
    | drop =>
      have dropped : run false tail = some last := by
        cases entry <;> simpa [run] using h
      exact .drop (ih dropped)
    | invalid => simp [run] at h

theorem implies_trans {a b c : Bool}
    (ab : implies a b = true) (bc : implies b c = true) :
    implies a c = true := by
  cases a <;> cases b <;> cases c <;> simp [implies] at *

theorem safe_weaken {entry ops last actual}
    (h : SafeTrace entry ops last) (entryKnown : implies entry actual = true) :
    ∃ final, SafeTrace actual ops final ∧ implies last final = true := by
  cases h with
  | done s => exact ⟨actual, .done actual, entryKnown⟩
  | read rest =>
    have actualTrue : actual = true := by simpa [implies] using entryKnown
    subst actual
    exact ⟨last, .read rest, by cases last <;> rfl⟩
  | write rest =>
    exact ⟨last, .write rest, by cases last <;> rfl⟩
  | drop rest =>
    exact ⟨last, .drop rest, by cases last <;> rfl⟩

-- A checked summary is safe even when the real entry has more initialized
-- bindings than the conservative must-analysis certificate claims.
theorem checkTrace_sound {entry exit ops actual}
    (ok : checkTrace entry exit ops = true)
    (entryKnown : implies entry actual = true) :
    ∃ final, SafeTrace actual ops final ∧ implies exit final = true := by
  cases result : run entry ops with
  | none => simp [checkTrace, result] at ok
  | some last =>
    have h : implies exit last = true := by simpa [checkTrace, result] using ok
    obtain ⟨final, safe, weak⟩ := safe_weaken (run_sound result) entryKnown
    exact ⟨final, safe, implies_trans h weak⟩

structure Summary where
  entry : Bool
  exit : Bool
  ops : List Op

-- The C++ adapter checks one summary for each CFG block/binding and checks
-- this implication along every CFG edge, including loop backedges.
def checkPath : Bool → List Summary → Bool
  | _, [] => true
  | incoming, block :: tail =>
      implies block.entry incoming && checkTrace block.entry block.exit block.ops &&
      checkPath block.exit tail

inductive SafePath : Bool → List Summary → Prop where
  | done : SafePath s []
  | next : SafeTrace s block.ops final → SafePath final tail →
      SafePath s (block :: tail)

theorem path_sound {incoming actual : Bool} {path : List Summary}
    (ok : checkPath incoming path = true)
    (known : implies incoming actual = true) : SafePath actual path := by
  induction path generalizing incoming actual with
  | nil => exact .done
  | cons block tail ih =>
    simp only [checkPath, Bool.and_eq_true] at ok
    obtain ⟨final, safe, outgoing⟩ :=
      checkTrace_sound ok.1.2 (implies_trans ok.1.1 known)
    exact .next safe (ih ok.2 outgoing)

-- A byte sequence uses unknown opcodes only as rejected operations.
def decode (byte : UInt8) : Op :=
  if byte == 0 then .read else if byte == 1 then .write
  else if byte == 2 then .drop else .invalid

def checkBytes (entry exit : Bool) (bytes : ByteArray) : Bool :=
  checkTrace entry exit (bytes.data.toList.map decode)

theorem checkBytes_sound {entry exit actual bytes}
    (ok : checkBytes entry exit bytes = true)
    (known : implies entry actual = true) :
    ∃ final, SafeTrace actual (bytes.data.toList.map decode) final ∧
      implies exit final = true :=
  checkTrace_sound ok known

-- The native checker scans each binding's events once, using this finite
-- transition system. Failure is absorbing, including across later writes.
def advance : Option Bool → Op → Option Bool
  | some true, .read => some true
  | some _, .write => some true
  | some _, .drop => some false
  | _, _ => none

def runSteps : Option Bool → List Op → Option Bool
  | s, [] => s
  | s, op :: tail => runSteps (advance s op) tail

theorem runSteps_none (ops : List Op) : runSteps none ops = none := by
  induction ops with
  | nil => rfl
  | cons op tail ih => cases op <;> simpa [runSteps, advance] using ih

theorem runSteps_equiv (entry : Bool) (ops : List Op) :
    runSteps (some entry) ops = run entry ops := by
  induction ops generalizing entry with
  | nil => cases entry <;> rfl
  | cons op tail ih =>
    cases entry <;> cases op <;> simp [runSteps, advance, run, runSteps_none, ih]

-- A carrier cannot be accessed immediately after it is discarded.
theorem drop_requires_redefinition (entry : Bool) (tail : List Op) :
    run entry (.drop :: .read :: tail) = none := by
  cases entry <;> rfl

-- Cleanup of an inactive carrier is harmless; the backend has an active flag.
theorem drop_idempotent (entry : Bool) (tail : List Op) :
    run entry (.drop :: .drop :: tail) = run entry (.drop :: tail) := by
  cases entry <;> rfl

def stateCode : Option Bool → Nat
  | some false => 0
  | some true => 1
  | none => 2

-- Serialize the proved finite transition/implication rules for C++.
-- The build compares this output byte-for-byte with the native header.
def rulesHeader : String :=
  let states := [some false, some true, none]
  let ops := [Op.read, Op.write, Op.drop, Op.invalid]
  let row (values : List Nat) := "    {" ++ String.intercalate ", " (values.map toString) ++ "},\n"
  let transitions := states.map fun s => row (ops.map fun op => stateCode (advance s op))
  let facts := [false, true]
  let implications := facts.map fun known => row (facts.map fun actual => if implies known actual then 1 else 0)
  "// Generated from proof/Initialization.lean; do not edit by hand.\n" ++
  "#pragma once\n\nnamespace taipan::initialization_rules {\n" ++
  "inline constexpr unsigned char transitions[3][4] = {\n" ++ String.join transitions ++ "};\n" ++
  "inline constexpr bool implications[2][2] = {\n" ++ String.join implications ++ "};\n}\n"

#print axioms checkBytes_sound
#print axioms path_sound
#print axioms runSteps_equiv
#print axioms drop_requires_redefinition
#print axioms drop_idempotent

end Memprove

def main (args : List String) : IO Unit :=
  match args with
  | [path] => IO.FS.writeFile path Memprove.rulesHeader
  | _ => throw (IO.userError "expected one destination for the initialization rules header")

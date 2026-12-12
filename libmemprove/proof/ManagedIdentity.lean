/- Field-sensitive abstract origins and interprocedural substitution.
   Identities here are mathematical values, not pointer addresses. -/
namespace Memprove.Managed

abbrev Path := List Nat
abbrev Identity := Nat
abbrev Fact := List Identity

structure Carrier where
  slot : Nat
  path : Path
  deriving DecidableEq

abbrev Objects := Carrier → Identity
abbrev Facts := Carrier → Fact
def valid (facts : Facts) (actual : Objects) : Prop :=
  ∀ carrier, actual carrier ∈ facts carrier

-- Replacing a field changes its subtree in the destination binding, not
-- another field or a different binding that still holds the old identity.
def replaceField {α : Type} (state : Carrier → α) (dst field : Nat)
    (replacement : Path → α) : Carrier → α :=
  fun c =>
    if c.slot = dst then
      match c.path with
      | [] => state c
      | f :: tail => if f = field then replacement tail else state c
    else state c

theorem replace_other_binding {α : Type} (state : Carrier → α) (dst field : Nat)
    (replacement : Path → α) (c : Carrier) (h : c.slot ≠ dst) :
    replaceField state dst field replacement c = state c := by
  simp [replaceField, h]

theorem replace_sibling {α : Type} (state : Carrier → α) (dst field sibling : Nat)
    (replacement : Path → α) (tail : Path) (h : sibling ≠ field) :
    replaceField state dst field replacement ⟨dst, sibling :: tail⟩ =
      state ⟨dst, sibling :: tail⟩ := by simp [replaceField, h]

theorem replace_field_sound {facts : Facts} {actual : Objects}
    {replacementFacts : Path → Fact} {replacement : Path → Identity}
    (old : valid facts actual) (new : ∀ p, replacement p ∈ replacementFacts p)
    (dst field : Nat) :
    valid (replaceField facts dst field replacementFacts)
      (replaceField actual dst field replacement) := by
  intro c
  rcases c with ⟨slot, path⟩
  by_cases h : slot = dst
  · cases path with
    | nil => simpa [replaceField, h] using old ⟨slot, []⟩
    | cons f tail =>
      by_cases same : f = field
      · simpa [replaceField, h, same] using new tail
      · simpa [replaceField, h, same] using old ⟨slot, f :: tail⟩
  · simpa [replaceField, h] using old ⟨slot, path⟩

structure Output where
  receiver : Bool
  path : Path
  deriving DecidableEq
inductive Dependency where
  | input (parameter : Nat) (path : Path)
  | fresh (output : Output)
  deriving DecidableEq

def interpret (inputs : Nat → Path → Identity) (fresh : Output → Identity) :
    Dependency → Identity
  | .input p path => inputs p path
  | .fresh label => fresh label

def abstractDep (inputs : Nat → Path → Fact) (fresh : Output → Identity) :
    Dependency → Fact
  | .input p path => inputs p path
  | .fresh label => [fresh label]

def instantiate (inputs : Nat → Path → Fact) (fresh : Output → Identity)
    (dependencies : List Dependency) : Fact :=
  dependencies.flatMap (abstractDep inputs fresh)

-- A returned leaf described by a parameter or a per-call fresh label is
-- covered by the caller's substituted origin set, even at a recursive call.
theorem substitution_sound {inputs : Nat → Path → Identity} {facts : Nat → Path → Fact}
    (known : ∀ p path, inputs p path ∈ facts p path)
    (fresh : Output → Identity) {deps : List Dependency} {dep : Dependency}
    (member : dep ∈ deps) :
    interpret inputs fresh dep ∈ instantiate facts fresh deps := by
  apply List.mem_flatMap.mpr
  refine ⟨dep, member, ?_⟩
  cases dep with
  | input p path => exact known p path
  | fresh label => simp [interpret, abstractDep]

theorem shared_fresh_identity (inputs : Nat → Path → Identity)
    (fresh : Output → Identity) (label : Output) :
    interpret inputs fresh (.fresh label) = fresh label := rfl

-- The set of dependency descriptions is a conservative may-summary. Extra
-- dependencies are harmless for coverage, and output paths stay distinct.
theorem summary_weaken {facts : Nat → Path → Fact} {fresh : Output → Identity}
    {a b : List Dependency} (included : ∀ d, d ∈ a → d ∈ b)
    {origin : Identity} (covered : origin ∈ instantiate facts fresh a) :
    origin ∈ instantiate facts fresh b := by
  obtain ⟨d, member, h⟩ := List.mem_flatMap.mp covered
  exact List.mem_flatMap.mpr ⟨d, included d member, h⟩

-- A may-alias relation covers equal concrete identities. It need not be
-- transitive (different branches can create different pairs of aliases).
abbrev Alias := Carrier → Carrier → Prop
def aliasValid (relation : Alias) (actual : Objects) : Prop :=
  ∀ a b, actual a = actual b → relation a b
def reference (actual : Objects) (dst src : Carrier) : Objects :=
  fun c => if c = dst then actual src else actual c
def copyRelation (relation : Alias) (dst src : Carrier) : Alias :=
  fun a b => relation (if a = dst then src else a) (if b = dst then src else b)

theorem reference_sound {relation : Alias} {actual : Objects}
    (known : aliasValid relation actual) (dst src : Carrier) :
    aliasValid (copyRelation relation dst src) (reference actual dst src) := by
  intro a b h
  by_cases ha : a = dst <;> by_cases hb : b = dst <;>
    simp [copyRelation, reference, ha, hb] at *
  all_goals apply known; first | assumption | rfl

def freshObject (actual : Objects) (dst : Carrier) (identity : Identity) : Objects :=
  fun c => if c = dst then identity else actual c
def freshRelation (relation : Alias) (dst : Carrier) : Alias :=
  fun a b => a = b ∨ (a ≠ dst ∧ b ≠ dst ∧ relation a b)

theorem fresh_sound {relation : Alias} {actual : Objects}
    (known : aliasValid relation actual) (dst : Carrier) (identity : Identity)
    (distinct : ∀ c, c ≠ dst → actual c ≠ identity) :
    aliasValid (freshRelation relation dst) (freshObject actual dst identity) := by
  intro a b same
  by_cases ha : a = dst
  · by_cases hb : b = dst
    · exact Or.inl (ha.trans hb.symm)
    · have eq : identity = actual b := by simpa [freshObject, ha, hb] using same
      exact False.elim (distinct b hb eq.symm)
  · by_cases hb : b = dst
    · have eq : actual a = identity := by simpa [freshObject, ha, hb] using same
      exact False.elim (distinct a ha eq)
    · exact Or.inr ⟨ha, hb, known a b (by simpa [freshObject, ha, hb] using same)⟩

theorem no_alias_if_excluded {relation : Alias} {actual : Objects} {a b : Carrier}
    (known : aliasValid relation actual) (different : ¬relation a b) :
    actual a ≠ actual b := fun same => different (known a b same)

theorem alias_join_sound {a b : Alias} {actual : Objects}
    (known : aliasValid a actual ∨ aliasValid b actual) :
    aliasValid (fun x y => a x y ∨ b x y) actual := by
  intro x y same
  rcases known with aOK | bOK
  · exact Or.inl (aOK x y same)
  · exact Or.inr (bOK x y same)

-- A task can read several different identities. Its synthetic reader is a
-- set of edges, not a new identity equating all of its inputs.
abbrev Captures := Nat → Identity → Prop
abbrev Readers := Nat → Carrier → Prop
def readersValid (edges : Readers) (jobs : Captures) (actual : Objects) : Prop :=
  ∀ site c, jobs site (actual c) → edges site c

theorem submit_sound {edges jobs actual relation}
    (validReaders : readersValid edges jobs actual) (known : aliasValid relation actual)
    (site : Nat) (inputs : Carrier → Prop) :
    readersValid
      (fun t c => if t = site then ∃ src, inputs src ∧ relation src c else edges t c)
      (fun t obj => if t = site then ∃ src, inputs src ∧ actual src = obj else jobs t obj)
      actual := by
  intro t c h
  by_cases same : t = site
  · simp only [same, if_true] at h ⊢
    obtain ⟨src, input, eq⟩ := h
    exact ⟨src, input, known src c eq⟩
  · simp only [same, if_false] at h ⊢
    exact validReaders t c h

theorem reader_reference_sound {edges jobs actual}
    (known : readersValid edges jobs actual) (dst src : Carrier) :
    readersValid (fun t c => edges t (if c = dst then src else c))
      jobs (reference actual dst src) := by
  intro t c h
  by_cases same : c = dst
  · simp only [reference, same, if_true] at h ⊢
    exact known t src h
  · simp only [reference, same, if_false] at h ⊢
    exact known t c h

-- Freshness must include objects held only by a child after parent rebind.
theorem reader_fresh_sound {edges jobs actual}
    (known : readersValid edges jobs actual) (dst : Carrier) (id : Identity)
    (fresh : ∀ t, ¬jobs t id) :
    readersValid (fun t c => c ≠ dst ∧ edges t c) jobs (freshObject actual dst id) := by
  intro t c h
  by_cases same : c = dst
  · exact False.elim (fresh t (by simpa [freshObject, same] using h))
  · exact ⟨same, known t c (by simpa [freshObject, same] using h)⟩

theorem finish_sound {edges jobs actual}
    (known : readersValid edges jobs actual) (site : Nat) :
    readersValid (fun t c => t ≠ site ∧ edges t c)
      (fun t obj => t ≠ site ∧ jobs t obj) actual := by
  intro t c h
  exact ⟨h.1, known t c h.2⟩

theorem write_excludes_readers {edges jobs actual}
    (known : readersValid edges jobs actual) (target : Carrier)
    (allowed : ∀ t, ¬edges t target) :
    ∀ t, ¬jobs t (actual target) := fun t shared => allowed t (known t target shared)

-- Liveness transfer is monotone: an over-approximation of successor demands
-- cannot lose any required surviving or newly generated demand.
def liveTransfer (out killed generated : Carrier → Prop) : Carrier → Prop :=
  fun c => generated c ∨ (out c ∧ ¬killed c)

theorem liveness_monotone {a b killed generated : Carrier → Prop}
    (included : ∀ c, a c → b c) :
    ∀ c, liveTransfer a killed generated c → liveTransfer b killed generated c := by
  intro c h
  rcases h with gen | ⟨out, notKilled⟩
  · exact Or.inl gen
  · exact Or.inr ⟨included c out, notKilled⟩

-- Owner facts used for the current-carrier exemption must have a derivation
-- from a real source. Merely satisfying a cyclic equality is insufficient.
inductive Grounded (seeds : List Nat) (next : Nat → List Nat) : Nat → Prop where
  | seed : x ∈ seeds → Grounded seeds next x
  | step : Grounded seeds next x → y ∈ next x → Grounded seeds next y

def grow (facts : List Nat) (next : Nat → List Nat) : List Nat :=
  facts ++ facts.flatMap next

theorem grow_grounded {seeds facts : List Nat} {next : Nat → List Nat}
    (known : ∀ x, x ∈ facts → Grounded seeds next x) :
    ∀ x, x ∈ grow facts next → Grounded seeds next x := by
  intro x h
  rcases List.mem_append.mp h with old | expanded
  · exact known x old
  · obtain ⟨p, member, edge⟩ := List.mem_flatMap.mp expanded
    exact .step (known p member) edge

theorem grounded_in_closed_set {seeds facts : List Nat} {next : Nat → List Nat}
    (source : ∀ x, x ∈ seeds → x ∈ facts)
    (closed : ∀ x y, x ∈ facts → y ∈ next x → y ∈ facts)
    {x : Nat} (proof : Grounded seeds next x) : x ∈ facts := by
  induction proof with
  | seed h => exact source _ h
  | step _ edge ih => exact closed _ _ ih edge

#print axioms replace_field_sound
#print axioms replace_other_binding
#print axioms replace_sibling
#print axioms substitution_sound
#print axioms summary_weaken
#print axioms reference_sound
#print axioms fresh_sound
#print axioms alias_join_sound
#print axioms submit_sound
#print axioms reader_reference_sound
#print axioms reader_fresh_sound
#print axioms finish_sound
#print axioms write_excludes_readers
#print axioms no_alias_if_excluded
#print axioms liveness_monotone
#print axioms grow_grounded
#print axioms grounded_in_closed_set
end Memprove.Managed

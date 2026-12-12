/- A logical array version is a symbolic identity, not a memory address.
   Facts are conservative sets of origins; copying a binding preserves its
   origin, while a new value/rebind changes only the destination binding. -/
namespace Memprove.Identity

abbrev Origin := Nat
abbrev Fact := List Origin

def covers (fact : Fact) (origin : Origin) : Prop := origin ∈ fact

def included (a b : Fact) : Prop := ∀ origin, covers a origin → covers b origin

theorem included_trans {a b c : Fact} (ab : included a b) (bc : included b c) :
    included a c := fun origin h => bc origin (ab origin h)

theorem join_left (a b : Fact) : included a (a ++ b) := by
  intro origin h
  exact List.mem_append_left b h

theorem join_right (a b : Fact) : included b (a ++ b) := by
  intro origin h
  exact List.mem_append_right a h

theorem unique_origin {origin root : Origin} (h : covers [root] origin) :
    origin = root := by simpa [covers] using h

theorem shared_singleton {left right root : Origin}
    (h₁ : covers [root] left) (h₂ : covers [root] right) : left = right :=
  (unique_origin h₁).trans (unique_origin h₂).symm

abbrev Bindings := Nat → Origin
abbrev Facts := Nat → Fact

def valid (facts : Facts) (actual : Bindings) : Prop :=
  ∀ p, covers (facts p) (actual p)

def rebind (actual : Bindings) (p : Nat) (origin : Origin) : Bindings :=
  fun q => if q = p then origin else actual q

def assign (facts : Facts) (p : Nat) (origin : Fact) : Facts :=
  fun q => if q = p then origin else facts q

theorem rebind_sound {facts actual p origin origins}
    (known : valid facts actual) (newKnown : covers origins origin) :
    valid (assign facts p origins) (rebind actual p origin) := by
  intro q
  by_cases same : q = p
  · simp [assign, rebind, same, newKnown]
  · simpa [assign, rebind, same] using known q

theorem rebind_preserves_others {actual : Bindings} {p q origin}
    (different : q ≠ p) : rebind actual p origin q = actual q := by
  simp [rebind, different]

theorem alias_sound {facts actual p q} (known : valid facts actual) :
    valid (assign facts p (facts q)) (rebind actual p (actual q)) :=
  rebind_sound known (known q)

theorem alias_same_identity (actual : Bindings) (destination source : Nat) :
    rebind actual destination (actual source) destination = actual source := by
  simp [rebind]

theorem edge_sound {a b : Facts} {actual : Bindings}
    (edges : ∀ p, included (a p) (b p)) (known : valid a actual) : valid b actual :=
  fun p => edges p (actual p) (known p)

theorem join_sound {a b : Facts} {actual : Bindings}
    (known : valid a actual ∨ valid b actual) :
    valid (fun q => a q ++ b q) actual := by
  intro p
  rcases known with h | h
  · exact join_left (a p) (b p) (actual p) (h p)
  · exact join_right (a p) (b p) (actual p) (h p)

-- An already checked source value supplies its actual origin and covering
-- fact. Edge weakenings model conservative block-entry summaries.
inductive CheckedPath : Facts → Bindings → Facts → Bindings → Prop where
  | done : CheckedPath facts actual facts actual
  | write : covers origins origin →
      CheckedPath (assign facts p origins) (rebind actual p origin) last final →
      CheckedPath facts actual last final
  | alias : CheckedPath (assign facts p (facts q)) (rebind actual p (actual q)) last final →
      CheckedPath facts actual last final
  | edge : (∀ p, included (facts p) (target p)) →
      CheckedPath target actual last final → CheckedPath facts actual last final

theorem path_sound {facts actual last final}
    (path : CheckedPath facts actual last final) (known : valid facts actual) :
    valid last final := by
  induction path with
  | done => exact known
  | write source _ ih => exact ih (rebind_sound known source)
  | alias _ ih => exact ih (alias_sound known)
  | edge edges _ ih => exact ih (edge_sound edges known)

#print axioms included_trans
#print axioms shared_singleton
#print axioms rebind_sound
#print axioms rebind_preserves_others
#print axioms alias_sound
#print axioms alias_same_identity
#print axioms join_sound
#print axioms path_sound
end Memprove.Identity

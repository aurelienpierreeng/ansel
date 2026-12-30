<!-- Provenance: every finding carries the commit it was established against. -->

# Masks: forms, history and the module enclosure

> **Verified against `42eca0e8fe` on 2026-09-29.**
>
> How shapes are stored, shared and persisted, and how far the enclosure of `src/develop/masks` has got.
>
> Each finding below is dated with the commit that established it. A finding is only as
> good as its hash: before acting on one older than the code you are changing, re-measure
> it — and re-date it here when you do. Where an earlier version of a claim was **wrong**,
> that is recorded rather than quietly corrected: how a claim was wrong is usually the more
> useful thing to know.

## "Mask" and "shape" name two different levels, and the tree does not yet say so

*Found `aded0a5493`, 2026-09-12.*

A **mask** is what a module blends with: the raster mask, the drawn mask, the parametric mask.
A **shape** is the level below the drawn mask — a circle, an ellipse, a brush, a polygon, a
gradient, and a group of those. So a module has one drawn mask, that mask is a group, and what the
group holds are shapes.

New code uses that vocabulary. `form` is NOT a third level: it is the legacy darktable spelling of
a shape, it is what the struct is called (`dt_masks_form_t`), and it stays — renaming it is not
part of this rule.

**The existing tree is not consistent with this yet**, and the sweep that makes it so is deferred
to a commit of its own. Until then, read every existing `mask` in an identifier as saying nothing
about which level it means, and do not take a name as evidence: `_module_create_own_mask()` makes
a group, `mask_form` is usually a shape. What IS already right, and must stay, is `mask` wherever
it genuinely names the blending level — `blend_params->mask_id`, `raster mask`, `parametric mask`,
`request_mask_display`, and the persisted `masks_history` table and its XMP key, which are a
storage format and may never be renamed at all.

**`develop/masks/masks.c` holds both levels and should be split along the same seam, in the same
pass.** Its 2000 lines are two files wearing one name, and the seam is already visible in the
layout rather than something that has to be invented:

- the SHAPE half — a shape's own life and nothing about who holds it: `dt_masks_create()` /
  `_ext()` / `dt_masks_free_form()` / `dt_masks_dup_masks_form()`, `dt_masks_form_duplicate()`,
  `dt_masks_duplicate_points()`, `dt_masks_form_move()`, the gravity centre, the rasterising entry
  points (`dt_masks_get_points_border()`, `dt_masks_get_area()`, `dt_masks_get_mask()` /
  `_roi()`), the sample-grid helpers, `dt_masks_form_get_own_hash()`, `dt_masks_version()` /
  `dt_masks_type_name()`, and the ~360-line `dt_masks_legacy_params_v1..v6` migration block, which
  is per-shape params and nothing else;
- the GROUP half — membership, i.e. what a module's drawn mask is made of: the whole
  `dt_masks_group_*` family and its `_resolve_member()` / `_find_holder()` / `_find_in_group()`
  helpers, `_group_create()` / `_group_from_module()` / `_set_group_name_from_module()`,
  `dt_masks_form_duplicate_in_group()`, `dt_masks_form_delete()`, `dt_masks_iop_use_same_as()`,
  `dt_masks_copy_used_forms_for_module()` and the unused-shape sweep.

Two practical notes for whoever does it. The obvious name for the second file, `masks/group.c`, is
TAKEN — its 1000 lines are the group shape's own `dt_masks_functions_t` table: the rasteriser that
folds the members with the combine operators, plus the group's mouse/key/expose handlers. That is
the group at the SHAPE level (a group is a shape like any other, which is exactly why it has a
functions table), not the membership graph; the membership half should take the name of the public
header it implements, `masks_group.c`. And the
DB/XMP persistence (`_read_mask_row()`, `dt_masks_read_masks_history()`,
`dt_masks_write_masks_history_item()`) is a third thing again, belonging with neither: it
serialises a shape's blob but is driven by the history, so it is the natural first piece to move
out and the one that settles whether the split is two files or three.

## Forms are refcounted, not deep-copied

*Found `137fed9830`, 2026-07-10.*

`dev->forms` (`dt_develop_t`) is the live, mutable `GList` of every mask shape and group
(`dt_masks_form_t*`) in the current image. Groups don't nest forms directly — a group's `points`
is a list of `dt_masks_form_group_t` entries (`{formid, parentid, state, opacity}`) referencing
sibling forms in the same flat `dev->forms` list by ID.

Every history commit that touches masks used to deep-copy the *entire* `dev->forms` list into
`hist->forms` (`dt_dev_history_item_t`), even when only one shape on one module changed. Forms
are now refcounted (`dt_masks_form_t.refcount`, `src/develop/masks/masks_history.{h,c}`) instead:

- `dt_masks_snapshot_current_forms()` takes a reference on each current `dev->forms` element
  instead of copying it. Multiple `hist->forms` snapshots (and `dev->forms` itself) can share the
  exact same `dt_masks_form_t*`.
- A commit that records the forms (`dt_dev_add_history_item_ext()`) first brings `dev->forms_hash`
  to them (`dt_dev_masks_update_hash()`), and its snapshot clears `dev->forms_changed`. That pair is
  what the darkroom's throttled mask commit (`_delayed_history_commit()`) compares with, and it
  commits only when the forms changed since. A hash left at the forms of an older commit makes it
  read an edit already recorded, a shape's context-menu slider for one, as one still to record:
  a mere hover over the shape then adds a history item and an undo step that change nothing.
  Measured 2026-12-21 on `36909520df`, one circle in a group, timing `dt_dev_masks_update_hash()`
  around that call with `dt_get_wtime()` over 71 commits of the circle's Size slider: 0.0026 ms
  on average, 0.004 ms at most. After the release, 42 s of hovering the circle add no history item.
- `dt_masks_replace_current_forms()` does the same for the forms it installs (undo, redo, history
  navigation, history read): they are those of a recorded state, so it brings `dev->forms_hash` to
  them and clears `dev->forms_changed`. A hash left at the forms of before an undo makes the next
  throttled mask commit read the undone state as an edit still to record: a click on the shape then
  adds a history item that changes nothing, and its undo step empties the redo list, so Ctrl+Y
  restores nothing. Measured 2026-12-21 on `998feb398f`, one circle in a group, two wheel notches,
  Ctrl+Z, a hover and a click on the circle, then Ctrl+Y (`-d undo -d history`): before, the click
  records an undo step and the redo does nothing; after, nothing is recorded between the undo and
  the redo, and the redo restores the notch. Timing `dt_dev_masks_update_hash()` in that call with
  `dt_get_wtime()` over its 4 calls: 0.001 to 0.011 ms for 3 forms.
- `dt_masks_cow_touch(dev, form)` is the copy-on-write gate: before *mutating* a form (move,
  resize, remove a group member...), check its refcount. If it's 1 (only `dev->forms` holds it),
  mutate in place. If it's shared (an undo/redo or history snapshot also references it), clone it
  first, splice the clone into `dev->forms` in place of the original, and mutate the clone —
  never mutate a form that might be observed by a frozen snapshot. Every mutation call site
  (mouse/keyboard event dispatchers in `masks.c`, `dt_masks_form_delete`, group add/move/ungroup,
  `blend_gui.c` group operations, the shape-manager panel in `libs/shape_manager.c`) must route through
  this before touching `form->points` or any other field. `dt_masks_cow_touch` also re-points
  `dev->form_gui->form_visible` if it was the form that got cloned — that's the only other raw
  `dt_masks_form_t*` cached outside `dev->forms`. It holds no reference, so a copy of it does not
  outlive a shape's event handler either ([`masks-gui.md`](masks-gui.md)).
- `dt_masks_replace_current_forms()` swaps `dev->forms` wholesale (used when history navigation
  rebuilds it) by releasing the old references and taking new ones — never a raw deep copy.
- `dt_masks_forms_snapshots_same(a, b)` tells whether two snapshots hold the very same objects, in
  order. Comparing pointers is exact because of the copy-on-write gate above: an edited form is a
  clone the older snapshot does not hold. A pipe asks it at each resync, of the forms its pieces
  were keyed against and the forms it takes, to know whether every piece drawing a shape must be
  re-keyed ([`pipeline-history.md`](pipeline-history.md)).
- `pipe->forms` (the pixel-pipeline's own snapshot, taken by every resync that commits pieces and
  held until the next one, `dev_pixelpipe.c`; the pieces are keyed against it) is shared by
  reference the same way. It has exactly one real consumer
  (`iop/retouch.c`, read-only), so no COW gate is needed on that side — `dt_masks_cow_touch`
  already guarantees a GUI-side edit clones instead of mutating a form an in-flight pipeline run
  is holding.

## Each module owns its mask group; what modules share is a shape

*Found `595ebac668`, 2026-09-02.*

`blend_params->mask_id` lives inside each module's own params blob, so several modules naming the
same group is *representable* — but it is not what anything builds, and code here should not
create it. A module owns ONE mask group of its own, named "Group <module>", and a shape or shape
group used by several modules is nested as a member of each of their masks.

That name is the masks module's own convention, not the caller's: `dt_masks_group_name_for_module()`
builds the string (published for the two consumers that have no form to write it into — the blend
panel's name-entry placeholder, and what it puts back when the user empties the entry), and
`dt_masks_group_set_name_from_module()` writes it, **id-keyed**, so the rename copies on write like
every other group mutation. It is NOT translated: it goes into the form, the database and the XMP,
so it may not depend on the language the group happened to be created in. The two creation paths
(`libs/shape_manager.c`'s `_module_create_own_mask()`, `develop/blend_gui.c`'s
`_blendop_masks_group_create()`) name the group AFTER `dt_masks_append_form()`, since an id resolves
against `dev->forms` and nowhere else — and they re-resolve the group by id afterwards, because a
fresh group already carries two claims (its creator's and the list's), so the touch inside the
setter genuinely clones it and the pointer they created would otherwise be an orphan that
`dt_masks_cow_touch()` leaves alone and every later mutation writes into the void.

That separation is what keeps the modules independent. A module's own mask carries its own combine
operators, opacities and member order, so attaching the same shape group to a second module cannot
disturb the first, and detaching it from one removes the membership from that module's mask alone.
Pointing several modules at one mask group would make every one of those settings — and every
detach — common to all of them. `_tree_row_assign_to_modules()` (`libs/shape_manager.c`) is the
path that creates a module's mask when it has none, and `dt_iop_gui_blend_set_drawn_mask_group()`
(`develop/blend_gui.h`) is the one that points `mask_id` at it, raises `DEVELOP_MASK_ENABLED |
DEVELOP_MASK_SHAPE`, refreshes the raster-mask source table and repaints whatever of the blend GUI
exists. It tolerates a module the user has never expanded (no `dt_iop_gui_blend_data_t`) and
commits nothing, so a caller wiring several modules commits per module and once for the forms.

There is no back-reference from a group to the modules using it, and there must not be one: the
answer is derived by walking `dev->iop`, which is what `_modules_owning_group()` does. Caching it
would buy nothing over ~80 modules and would cost an invalidation problem, since `dev->iop` is
rebuilt on module add/remove and on history navigation — stored raw module pointers would dangle.
`_module_owning_group()` returns the first of them, which is all a tree row storing one module can
show; anything asking *who renders this group* wants the list.

## The same shape applied twice in one mask is legal, and not always a no-op

*Found `de50cecde7`, 2026-09-02.*

A module renders one group, that group can nest others, and nothing stops a shape from sitting in
both. Whether the second application changes anything depends entirely on the combine operator
(`develop/masks/group.c`): union is `max(dst, src·opacity)` and intersection `min(b1, b2·opacity)`,
both idempotent — but difference is `b1·(1−b2)`, so applying it twice gives `b1·(1−b2)²`, and
exclusion does not settle either. **So a duplicate instance must never be greyed out or refused as
redundant**: the panel would claim an absence of effect the pipeline does not honour. Mark it and
leave it alone. `dt_masks_group_first_use()` answers which application the later ones are read
against, walking in compositing order — a group's members in their own order, descending into a
member group at the position that group sits at.

Compositing order is that walk, forward: `dt_masks_group_get_mask()` fills its buffers walking
`points` forward and folds them in the same index order, so the topmost member is the base and each
later one combines onto the result of those above it. A list that does not show that order does not
show what the mask does — which is why the Drawn tab's mask tree is built in one pass
(`_blendop_masks_group_tree_append`). Its *available shapes* list below deliberately keeps groups
first instead: that one is a catalogue to pick from, not a rendering order.

Note `nb_ok` is only incremented for members that actually rasterize something: a shape that draws
nothing (`DT_MASKS_RASTER_EMPTY`) occupies a row in the list but no rank in the composition, so the
displayed rank and the effective one can differ by one.

## The unused-shape sweep's used-set is not a subset of the snapshot it sweeps

*Found `51b5f9dbd3`, 2026-08-31.*

"Delete unused shapes" in the shape manager (`libs/shape_manager.c`, `dt_masks_cleanup_unused()`) keeps a
form when some history entry's `blend_params->mask_id` names it, or names a group that
transitively contains it. Those ids are collected by walking history from the bottom up, and they
are **not** a subset of the `hist->forms` snapshot being swept: a module whose drawn mask was
since dropped keeps its old `mask_id` in every history entry it ever wrote, and no form in a
later snapshot answers to it. The set is therefore unbounded with respect to the snapshot, and
must live in a hash set — `_cleanup_unused_recurs()` sizing a table on `g_list_length(forms)`
filled it with ids that match nothing and ran out of slots before the one live group's membership
was walked, deleting shapes from the tail of that group inward while the module was still using
them. Measured on a 20-step history: four departed groups (`colorbalancergb`, two `toneequal`, an
older `exposure`) took four of the eight slots an 8-form snapshot allowed, the live group and its
first three members took the rest, and the group's last two shapes were swept.

Marking an id and recursing into it are now the same step, which also bounds a group that
contains itself through a chain of member groups — the old code broke out of its scan on an
already-seen id but recursed regardless, so such a cycle did not terminate.

A swept form's snapshot reference is **handed to `dev->allforms`**, not released: a form read back
from `masks_history` is built by `dt_masks_create()` and its snapshot membership is its only
claim, so unref-ing at that point would free an object `dev->forms` may still hold by address. One
`allforms` entry per transferred claim is what keeps teardown balanced; do not "fix" the missing
unref.

The sweep is history-wide by necessity: `main.masks_history` stores one row per (history step,
form), so a shape only really leaves the database once **every** snapshot has stopped naming it —
hence the rewrite of every `hist->forms` in place, after which `dev->forms` is re-pointed at the
topmost surviving snapshot.

That is still undoable, and the menu handler opens the undo record itself, **before** the sweep.
`dt_dev_add_history_item()` opens one of its own, but by then every snapshot has been rewritten
and the "before" state it would capture is the swept one; `dt_dev_history_undo_start_record()`'s
depth counter makes the inner pair a no-op, so the recorded pair spans the whole operation. What
makes the restore work is that `dt_history_duplicate()` copies each item's forms **list**
(`g_list_copy` plus one reference per form) instead of aliasing it: the record owns its own
cells, the sweep's `g_list_remove()` on the live items cannot reach them, and every swept shape
stays alive as long as the record holds it. `_pop_undo()` rewrites the database from the restored
history, so the `masks_history` rows come back too. Measured round trip on one image:
65 rows / 23 forms → 70 / 22 after the sweep → 65 / 23 after undo, the swept shape restored and
nothing else moved.

That rewrite is in-memory only. `main.history` and `main.masks_history` are deleted and
re-inserted wholesale from `dev->history` by `_write_history_from_state()`, and nothing on this
path triggers it — so the menu handler commits a mask-manager history entry
(`dt_dev_add_history_item(dev, NULL, FALSE, TRUE)`) after the sweep, the way every other forms
mutation in `libs/shape_manager.c` must. Without it the swept shapes stay in the database and come back
on the next read, and the pipeline never resyncs. Measured on a 20-step history: 60 rows / 24
forms before, 58 / 22 after, with exactly the two orphans gone and one extra history step.

The sweep also takes `dev->history_mutex` as **writer** for its whole span. The async DB write
job walks `hist->forms` with the lock released; its snapshot references keep each history *item*
alive but say nothing about the list cells `g_list_remove()` frees under it. Order is
`history_mutex` outer, `masks_mutex` (taken by `dt_masks_replace_current_forms()`) inner — the
same way a history commit takes them.

## A form mutation that never reaches a history commit is invisible to undo/redo

*Found `137fed9830`, 2026-07-10.*

`dt_dev_add_history_item_ext()` (`dev_history.c`) is the only place that turns the current
`dev->forms` state into a `hist->forms` snapshot, and only when
`dt_iop_module_needs_mask_history(module)` is true for the committing module. **Any code path
that mutates `dev->forms` (directly or via `dt_masks_form_delete`/group helpers) must be followed
by a `dt_dev_add_history_item()` call**, or the mutation only ever exists in live memory.

Undo/redo (`_pop_undo`, `dev_history.c`) replaces `dev->history` with a duplicate of the
recorded `before_snapshot`/`after_snapshot` (`dt_history_duplicate`, itself ref-sharing) and calls
`dt_dev_pop_history_items_ext()`, which rebuilds `dev->forms` from the `hist->forms` of the
**last history item that actually has one** — walking backwards over items with
`hist->forms == NULL`. If a mutation was never committed, every subsequent history navigation
silently falls back to whatever was last actually recorded and the live edit is lost. Confirmed
bug instances, found by auditing every handler in `libs/shape_manager.c` for a trailing
`dt_dev_add_history_item()`/`_add_masks_history_item()` call: `_tree_delete_shape` (delete),
`_tree_moveup`/`_tree_movedown` (reorder inside a group — silently lost on next undo/redo), and
`_tree_duplicate_shape` (the duplicate was also never attached to the source shape's parent group
via `dt_masks_group_add_form`, so it was an orphan on top of being uncommitted). All four are
fixed; audit any *new* handler in `libs/shape_manager.c` / `blend_gui.c` that mutates forms without a
trailing commit before trusting its undo/redo behavior.

## Items merged below a history carry their forms into every snapshot above them

*Found `5632537f6e`, 2026-10-21; measured with styles on `6898be8fb6`, 2026-10-21.*

Since `dev->forms` is rebuilt from the last snapshot (above), a form is part of the edit only if
the topmost snapshot holds it. A paste or a style in *prepend* mode (`DT_HISTORY_MERGE_PREPEND`,
`develop/history_merge.c`) puts its items below the destination's: their own snapshots hold the
pasted forms, but the destination's snapshots above them were taken before those forms existed.
`dt_history_merge()` therefore snapshots the destination's forms before anything is copied --
before the topological solve, which copies the contents of the instances it creates -- and
`dt_masks_history_carry_new_forms()` adds every form gained since to each destination snapshot
that lacks its id. A snapshot that already holds the id keeps its own version: in prepend the
destination wins conflicts. Append needs nothing, the pasted items go on top.

Measured headless through `dt_history_copy_and_paste_on_image()` on two Sony ARW files, pasting a
retouch with 45 shapes (46 forms with its group) onto an image whose own retouch is a second
instance: before, 46 forms after the paste and the pasted group unresolved -- the pasted item's
snapshot held 92 forms, the destination's two above it 46; after, 92 forms and both groups resolved,
45/45 members each, read back from the database. A destination with no snapshot of its own never
loses anything, since the pasted items' snapshot is then the topmost: a blank image keeps its shapes
in every mode, with or without the carry.

A style goes through the same merge, so it lost its shapes the same way. Measured the same way with
a style taken from the source image (46 stored shapes) and applied by `dt_styles_apply_to_image_merge()`
onto the same destination: in prepend, 46 forms and the style's group unresolved before, 92 forms
and both groups resolved after; append brings 92 forms either way. The carry costs rows, since each
destination snapshot above now holds the merged forms too: the prepended image writes 276 rows to
`main.masks_history` where the appended one writes 184.

## Same-thread rwlock reentrancy

*Found `137fed9830`, 2026-07-10.*

Committing masks more often surfaces a pre-existing, unrelated hazard: `dt_dev_pixelpipe_change()`
can be re-entered by the same thread while it already holds `history_mutex` as writer (a
history-commit path resyncing the virtual pipe mid-commit). glibc's default
`PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP` policy self-deadlocks such a thread as soon as a
second thread is queued for the write lock. Fixed by porting the same-thread recursive-writer
tracking that already existed in the `_DEBUG` build of `dt_pthread_rwlock_t`
(`system/dtpthread.h`: `writer` + `writer_depth` fields) into the release path too — a thread
that already holds the write lock cannot race itself, so letting it re-enter (as reader or
writer) is safe. `try*` locks keep their "is it locked by anyone?" probe contract and still
report busy on same-thread reentry, so callers relying on that semantic are unaffected.

## DB/XMP persistence still duplicates content per history step

*Found `137fed9830`, 2026-07-10.*

`masks_history` (SQL table) and `Xmp.darktable.masks_history[N]` (XMP array) store one
row/entry per (history step, formid), with no dedup — the in-memory refcounting above stops at
the persistence boundary, so a form shared unchanged across 100 history steps still gets its
points BLOB serialized 100 times on every commit (`dt_dev_write_history_ext` rewrites the whole
image's history + masks_history every time). Known, not yet fixed — see
`doc/masks_history_dedup.md` for the full design (developed on a dedicated branch, merged only
when Ansel 1.0 is prepared, per explicit instruction not to migrate any user's live DB
prematurely).

## A style stores the shapes its items use

*Found `74f2f56c5e`, 2026-10-21; which shapes come is chosen in the edit dialog since `9fbc8744c0`, 2026-10-21.*

A style is a copy taken now and pasted later, so it carries what a paste carries: the shapes its
items' masks are drawn with. `data.style_shapes` (data schema 10) holds them, one row per form in
the layout of `main.masks_history`, keyed by the style alone: a style has one flat set of shapes,
as `dev->forms` is one flat list.

**Which.** Every shape its items' masks use: a drawn mask's as well as those of a module that
draws its own (`IOP_FLAGS_INTERNAL_MASKS`: retouch, spots). Nothing is chosen when the style is
created or edited: it stores them all, and which of them applying it brings is set apart, below.

**From where.** An item taken from an image takes its group as the image's history holds it *at
that item* (`dt_masks_history_forms_at()`, the accumulation rule of
`dt_dev_pop_history_items_ext()`), not at `history_end`: the dialog lists the redo tail too, and an
item above `history_end` can name a group the forms at `history_end` lack. Two items naming one form
keep the later item's state. An item an edit keeps keeps the shapes the style had; an item whose
blend params predate the current blend version has none, since no style stored shapes then.

**Applying.** `_styles_prepare_source_dev()` puts the shapes in the source dev's forms, and
`_styles_rebuild_history_from_items()` gives each item whose blend params name a group a snapshot
of them. Without that snapshot `dt_dev_pop_history_items_ext()` empties `dev->forms` (it keeps the
last snapshot, and there is none), and the merge then finds nothing to copy. From there merge and
replace carry them exactly as they carry a paste's: in prepend, a module the destination already
has keeps its own mask, and the shapes of one it lacks reach the destination's snapshots above it
(see above). At export, `dt_styles_apply_style_items()` merges one
module at a time from a dev that holds only the shapes, because
`dt_history_merge_module_into_history()` copies forms from a dev and from nothing else.

**Which come.** Each module instance of the style whose drawn mask has stored shapes chooses
whether applying the style brings them: `data.style_items.apply_shapes` (data 10, `1` by default).
The choice is the instance's (operation and `multi_name`): `dt_style_repository_set_apply_shapes()`
sets it on all its items at once, and one item of it set off decides for all of them, so an item an
edit adds to an unchecked instance from an image comes without its shapes too.

The edit dialog sets it, in a *shapes* column. A row has a box when its item has shapes where the
row takes it from: the style's stored shapes for an item kept from the style
(`dt_styles_get_items_with_shapes()`), the image's history for an item updated or added from the
selected image (`dt_styles_get_image_items_with_shapes()`). The list has one row per history item
while the choice is the instance's, so every row of an instance follows its box. A box starts where
the style has it (`dt_styles_get_shapes_modules()`), checked for an instance the style lacks, and
saving writes the choice of each instance with a box on an included row
(`dt_styles_set_shapes_modules()`), after the edit or the duplicate. A module that draws its own
shapes never has a box: its shapes always come. The create dialog has no column, so a new style
brings every shape.

A copy of the style keeps the choice, and a `.dtstyle` carries it as `<apply_shapes>0</apply_shapes>`
inside a `<plugin>`, written only when off, so a file whose boxes are all checked is what an older
build writes; older parsers ignore an element they do not know inside `<plugin>`. Every application
follows it, the styles module, the Styles menu, a style at import, the studio pool and export alike,
because `_styles_applied_shapes()` reads it where they all meet: `_styles_prepare_source_dev()` and
`dt_styles_apply_style_items()`.

A drawn mask that comes without its shapes arrives with its blend params unchanged, so it names a
group the image lacks: `_develop_blend_init_drawn_mask()` fills a drawn mask whose group is missing
(1, or 0 when the mask is inverted), and the module applies as if it had no drawn mask until shapes
are drawn on the image. The merge reports the missing group on stderr, as it does any form it
cannot find.

That export path applies a style's items **newest first**: `dt_styles_get_item_list()` reads them
`ORDER BY num DESC`, prepends each and reverses the list, which leaves them descending. Of several
items of one module, the oldest is therefore merged last and wins, its params and its mask alike.
Measured on a style holding three exposure items: the export dev's exposure params differ from the
source's final ones, with or without shapes, and match them once the list is applied oldest first.

**The file.** A `.dtstyle` carries them as `<shapes><shape formid type name version points_count
points source/></shapes>` after `<style>`, every value an attribute. Older parsers, darktable's and
Ansel's, match `name`, `description` and `iop_list` by element name wherever the element sits, so a
`<name>` inside a shape would rename the style in an older build; an attribute is ignored. Points
and source are encoded as the XMP blobs are.

**Reading one back.** A row is checked when it is read, not when it is imported:
`_masks_form_from_row()` refuses a row whose type has no shape functions, whose source is shorter
than two floats, or, at the current mask version, whose points blob is shorter than its point
count needs. A row of an older mask version is read at its stored point size, the rest zeroed:
the conversions v3→v4, v4→v5 and v5→v6 fill fields appended to the ellipse and gradient points, so
those rows are legitimately shorter. A style's shape of another mask version is refused rather than
converted, since v1→v2 and v2→v3 need the image's geometry.

Measured with a scratch program on an image with 45 retouch shapes and a drawn mask added on
exposure: the style stores 48 shapes, and 46 without the exposure items (the retouch group and its
45 members). Of the style's three exposure items, the one naming the stored group is the only row
with a box, and so is its image row; no other module has one. Checked, append and replace onto a
fresh image bring the retouch group with its 45 members resolved and exposure's mask; prepend keeps
the destination's exposure. Unchecked, all three and the export path bring the retouch group and 46
forms, and exposure arrives in drawn mode with `mask_id` 434343 and no such group. A duplicate keeps
the box unchecked, a `.dtstyle` saved, deleted and imported back keeps it and its 48 shapes, and a
style whose boxes are all checked writes no `apply_shapes`. With one of exposure's three items set
back to on in the database, as an edit adding an item to an unchecked instance leaves it, the box
still reads unchecked and the four paths still bring 46 forms. The item left on is the only one
naming a held group, so a choice read item by item shows the box checked and brings exposure's
shapes in append and replace, as measured on a build that read it so. A duplicate and an edit keep
48, and an edit adding exposure from the image to the 46-shape style gives 48, listed checked.
Creating a style whose items use shapes takes 7.2 to 12.3 ms, for loading the image's history once.
Opening the edit dialog reads the style's side in 0.5 ms and the image's in 2.5 ms, for loading its
history. The data 9 to 10 step, replayed on a copy of a real data library of 33 styles and 223 items, leaves
every item at `apply_shapes` 1, and the build opens it at 10.

Presets still carry no shapes.

---

## The masks module is being enclosed, and the ratchet counts the way out

*Found `70f377b5d2`, 2026-08-28.*

`src/develop/masks` is not a closed module yet: **four** files outside it
(`develop/blend_gui.c` 34, `libs/shape_manager.c` 13, `iop/retouch.c` 12, `iop/spots.c` 9) reach
directly into `dt_masks_form_t` and friends, **one** place `malloc`s a masks type by hand
(`iop/spots.c:151`), and `->forms` is walked
as a plain `GList` all over `develop/`. The audit behind that is issue #1299; the plan is to drain
it phase by phase rather than in one break.

**`tools/check_module_boundaries.sh` section 9 counts the remaining leaks, and the counts may only
FALL.** Adding a new external struct access, a new includer of `masks.h`, a new hand-rolled
allocation or a new raw `->forms` walk fails CI. So does *removing* one without lowering the
baseline in the same commit — that is deliberate: it is what stops a phase from half-landing and
the ground being quietly given back later.

Two things about those counters a future editor should not "improve":

- **The member list is curated to names no other struct in the tree uses** (`formid`,
  `form_dragging`, `creation_formids`, …) and deliberately omits the ambiguous ones a masks form
  shares with everything else (`points`, `type`, `name`, `state`, `opacity`). It therefore
  undercounts — the full census found ~385 accesses by reading declarations, the gate reports
  **68** (16 of them writes) — and that is the right error for a gate. Widening it buys a bigger number and loses the
  property that every match is real.
- **There is no longer a known false positive, and all 16 write matches are real.** This
  previously said `supervisor.c`'s own event struct carried a `formid` that matched on the left
  of `e->formid = form->formid`, and invited discounting one write. That field was renamed to
  `form_id` when the file was converted (`bb79688107`, 2026-08-28), and `supervisor.c` now asks
  `dt_masks_form_get_info()` instead of reading the struct — which is also why the file count
  above fell from five to four and the member count from 102 to 68.

## Which blending spaces a module may use follows the profile each conversion uses

*Found `7279e56f50`, 2026-09-17.*

`dt_develop_blend_default_module_blend_colorspace()` (`develop/blend.c`) answers from the module's
`blend_colorspace()` alone: Lab for a Lab module, RGB (scene) for an RGB one, whatever its place in
the pipe.

`dt_develop_blend_colorspace_is_compatible()` answers "may this module blend in that space" from the
profile each conversion actually uses, not from the space's name. The Lab conversion always goes
through the pipe's working profile (`pixelpipe_cpu.c`), so Lab is offered only to Lab modules and
RGB modules whose position answers to the working profile. RGB (scene) takes the profile of the
module's own position -- input, working or output, TRC included -- in
`dt_develop_blendif_init_masking_profile()`, so it is valid everywhere, display-encoded data
included. Which profile a position answers to is decided once, by
`dt_ioppr_get_module_profile_stage()` (`develop/iop_profile.c`), which
`dt_ioppr_get_pipe_current_profile_info()` also picks its profile from: the blending code asks it
rather than comparing orders against `colorin`/`colorout` itself, so the menu cannot drift from the
conversion. An instance parked at `INT_MAX`, not placed in the pipe yet, counts as the working
space. Where a module sits against a tone mapper is deliberately NOT a rule:
which module tone-maps, if any, is the edit's choice, so RGB (display) stays offered before filmic
and RGB (scene) after it. The mask options menu (`_blendif_options_callback()`, `blend_gui.c`) lists
all three spaces and greys out the incompatible ones, except the one the edit already uses: an edit
loaded from an older version, or a module moved since, must still show its own space as selectable.

Generated presets name no blending space: `init_presets()` is handed the module TYPE, and only an
instance answers `blend_colorspace()`. `dt_gui_presets_add_generic()` stores
`DEVELOP_BLEND_CS_NONE`, and `_resolve_presets_blend_colorspace()` (`develop/imageop.c`, end of
`_init_presets()`) rewrites every such row with the space of an instance built without a pipe,
through `dt_develop_blend_resolve_default_colorspace()` (space plus the boost factors that space
starts from). NONE must not survive in the database: auto-applied presets are copied into history
rows and XMP as they are, and several readers compare blend params byte for byte against a module's
own -- `_process_history_db_entry()` clears an auto-applied preset's `DEVELOP_MASK_ENABLED` only on
an exact match with `default_blendop_params`, and the presets menu finds the active and the default
preset the same way.

## A mask or channel preview is converted back like any output; the conversion keeps alpha

*Found `b233b15241`, 2026-09-16.*

The blend authors a preview in the BLENDING space so that the ordinary conversion back to the
module's output space lands it where `gamma` expects it: Lab blending renders its grey channel
values in RGB and converts them to Lab on purpose (`blendif_lab.c`, the `is_lab` branch of
`blendop_display_channel`), and the mask itself rides in alpha. `pixelpipe_cpu.c` and
`pixelpipe_gpu.c` therefore convert a preview back exactly as they convert pixels. Skipping that
conversion for previews -- a raw copy of the blend buffer -- is correct only when the blending space
equals the module's, and flattens every preview otherwise: a Lab module blended in RGB (scene)
hands RGB greys to a downstream that reads them as Lab. The copy existed to dodge
`_transform_rgb_to_lab_matrix()` (`colorprofiles/iop_profile.c`) dropping alpha, which is now
preserved there as its Lab-to-RGB sibling and the OpenCL kernels already did. Any colorspace
transform a preview can cross owes the same: carry channel 3 through.

The picker behind the blending tabs converts the sampled buffer in two steps
(`_color_picker_convert_buffer()`, `common/color_picker.c`): first into the family the tab derives
from -- Lab for Lab/LCh, RGB for RGB/HSL/JzCzhz, the only step needing the profile -- then into the
tab's space. Enumerating direct pairs missed Lab -> JzCzhz, Lab -> HSL and RGB -> LCh, i.e. every
module blended outside its own family, and those tabs fell back to raw statistics of the wrong space.

Those pickers are fed by `DT_SIGNAL_CONTROL_PICKERDATA_READY`, the same signal as a module's own
picker, dispatched by `_iop_color_picker_data_ready_callback()` (`develop/imageop_gui.c`) to
`blend_color_picker_apply()` first. Every module that blends subscribes, not only the ones with a
`color_picker_apply` of their own: gated on the latter, the blend pickers of some forty modules
(atrous, sharpen, vignette, ...) sampled on every move and never showed it, refreshing only when
re-activated through another path.

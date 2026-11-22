# Extract

[中文](extract.zh.md)

`Extract<T>` redirects an ECS system parameter to the source world's data while
the system runs in a sub-app. Rendering uses this temporary source-world proxy
to transfer main-world state into render-owned storage.

## Component and resource plugins

`epix.extract` (header `<epix/extract.hpp>`) depends only on App and ECS. Add the
`ExtractPlugin` to the **target** app before adding the plugins for its outputs:

```cpp
// Position and SceneSettings are copyable values in the source world.
// PositionSnapshot is a component owned by the target world.
struct Position { float x; };
struct PositionSnapshot { float x; };
struct SceneSettings { int quality; };

template <>
struct epix::extract::ExtractComponent<PositionSnapshot>
    : epix::extract::ExtractComponentBase {
    using Source = epix::ecs::Ref<Position>;

    static PositionSnapshot extract(const epix::ecs::QueryData<Source>::Item& source) {
        return {source->x};
    }

    static void sync(epix::ecs::Mut<PositionSnapshot> target,
                     const epix::ecs::QueryData<Source>::Item& source) {
        if (target.get().x != source->x) target.get_mut().x = source->x;
    }
};

static_assert(epix::extract::extract_component<PositionSnapshot>);
static_assert(epix::extract::extract_resource<SceneSettings>);

void add_extraction(epix::app::App& target) {
    target.add_plugins(epix::extract::ExtractPlugin{},
                       epix::extract::ExtractComponentPlugin<PositionSnapshot>{},
                       epix::extract::ExtractResourcePlugin<SceneSettings>{});
}
```

The template argument is the **target** type. The unspecialized traits copy
construct it from a source component or resource of the same type on first
publication and copy assign into an existing target when the source `Ref<Out>`
or `Res<Out>` was added or modified. Custom traits must supply both `extract`
and `sync`; their contracts are checked by `extract_component` and
`extract_resource`, respectively.

- A component trait defines readonly query data `Source` (for example
  `const T&` or `Ref<T>`), a stable membership `Filter` (not a per-run
  `Added`/`Modified` selection), and a readonly system `Param`; inheriting
  `ExtractComponentBase` supplies default `Filter = ecs::Filter<>` and
  `Param = std::tuple<>` (and allows omitting `param` in `extract`/`sync`
  when `Param` is `std::tuple<>`). A resource trait defines a readonly `Param`,
  which can combine resources and queries. Hooks receive
  `const QueryData<Source>::Item&` (`const QueryItem<Source>&`) and
  `const SystemParam<Param>::Item&` (stripping references before adding
  `const&`; if `Param` is `Context&`, for example, hooks receive
  `const Context&`).
- `extract` returns an owning `Out` by value and is called only when there is no
  target output. `sync` returns `void` and updates existing outputs in place,
  handling any change filtering directly as needed. The plugin calls it with a
  mutable wrapper lvalue (`Mut<Out>` for components, `ResMut<Out>` for
  resources). Read through `get()` and write with `get_mut()` to avoid marking
  no-ops as changes. Accepting `Out&` also works, but its implicit mutable
  conversion marks the target changed on entry.
- The first component pair is established only when the source matches the
  trait's query and its required parameters validate. Losing membership or a
  required param later queues withdrawal of that output: the pair and target
  entity identity stay alive while another extracted component remains (or is
  simultaneously extracted in the same apply step), and the target entity is
  automatically despawned once its last extracted output is withdrawn. Valid
  input returning while the pair is kept recreates the output on the same
  target entity. An empty optional param still validates and is passed to the
  hooks.
- `target.extract(source)` establishes and repairs **entity identity** before
  running `ExtractSchedule`. It syncs existing outputs **during** the schedule.
  Output creation and withdrawal are structural commands: the default final
  apply publishes them before `extract` returns. If you disable final apply,
  apply that run's deferred buffers before starting another extraction on the
  same target. F does this in Render's `Begin` stage. Use `target.extract(source)`
  rather than running `ExtractSchedule` directly: the extraction callback
  maintains pairs and enforces this boundary. Do not loop extraction systems
  with unapplied buffers from the previous iteration. Hooks must not retain
  source items or references after returning.
- If `Schedule::needs_apply_deferred()` reports an unfinished apply boundary,
  `target.extract(source)` logs an error and skips the new run before changing
  pairs or reading source parameters. It does not apply old buffers for you.
  An executed deferred producer can still need an apply boundary even if it
  enqueued no commands, for example when the schedule aborts before final
  apply. After a failed apply, retry `Schedule::apply_deferred` successfully
  before extracting again. The O(1) status is for use between schedule
  operations, including after an exception, not while a schedule operation is
  running. It checks the schedule's producers, not either World's own queue.

### Reading entity pairs

`Query<TargetEntities>` returns a `TargetEntities` item and `Query<SourceEntity>`
returns a `SourceEntity` item. Both read private mapping components owned by Extract.
On a source, `TargetEntities::get(WorldId)` looks up one peer and `entries()` lists
all peers. The item and its span borrow the mapping; copy individual pairs if you
need them after a structural change. On a target, `SourceEntity` holds its source
WorldId and Entity by value and can be kept as a map key. Use `Opt<TargetEntities>`
to include unpaired sources. One source can feed several target worlds. Each target app stays
bound to its first source world; moving an app preserves its world ID.

An Extract system can read both ends, even before deferred outputs are visible:

```cpp
using epix::app::Extract;
using epix::ecs::Entity;
using epix::ecs::Item;
using epix::ecs::Query;
using epix::ecs::WorldId;

void read_pairs(
    WorldId target_world,
    Extract<Query<Item<Entity, epix::extract::TargetEntities>>> sources,
    Query<epix::extract::SourceEntity> targets)
{
    for (auto&& [source, links] : sources.iter()) {
        if (auto target = links.get(target_world)) {
            std::optional<epix::extract::SourceEntity> peer = targets.get(*target);
            // peer->id() identifies the source even if the extracted output is pending.
        }
    }
}
```

The unwrapped `WorldId` is the target world ID. Use `Extract<WorldId>` if you
need the source world ID instead.

Clearing or despawning a source retires its old target entity at each target's next
extraction boundary. Clearing a target leaves the cleared entity alive and unpaired;
if still needed, Extract creates a fresh peer. Target despawn invalidates only that target world's
entry; if an extractor still matches and validates at the boundary, it can
establish a fresh pair. A stale ID does not refer to a recycled entity. When the
last extracted output on a paired target entity is withdrawn, that target entity
is automatically despawned at the apply boundary and its `TargetEntities` entry
is cleared; withdrawing only one output while another remains (or simultaneously
swapping components in the same apply step), or removing an output component
directly on the target world while the source still matches, preserves the pair.
If an observer throws while a detach notification is being handled, Extract
keeps that notification and the rest of the batch for the next synchronization.
Already completed notifications are not replayed.

## Setting up a custom sub-app

```cpp
struct RenderAppTag {};
AppLabel render_label{RenderAppTag{}};
inline struct ExtractScheduleTag {} ExtractSchedule;

App& render_app = app.sub_app_or_insert(render_label);
render_app
    .add_schedule(Schedule{ExtractSchedule})
    .set_extract_fn([](App& sub_app, World&) {
        sub_app.run_schedule(ExtractSchedule);
    });
```

`App::extract(source_app)` temporarily inserts `ExtractedWorld` into the
destination world, calls the configured extract function, and removes the
temporary resource afterward. Runners that pipeline sub-apps call this method
at the synchronization boundary.

If the callback throws, `App::extract` logs the exception and returns after
removing the temporary resource. The built-in renderer installs `ExtractPlugin`
on its `render::Render` target app.

## Using `Extract<T>`

```cpp
void extract_sprites(
    Extract<Query<Item<Entity, const Position&, const Sprite&>>> sprites,
    ResMut<ExtractedSprites> destination)
{
    for (auto&& [entity, position, sprite] : sprites.iter()) {
        destination->update(entity, position, sprite);
    }
}

render_app.add_systems(ExtractSchedule, into(extract_sprites));
```

`Extract<Query<...>>` reads the source world while the unwrapped
`ResMut<ExtractedSprites>` accesses the sub-app world. The same pattern works
for resources, events, and other non-deferred system parameters. `Extract<T>`
preserves the wrapped parameter's mutability: `Extract<ResMut<T>>` is valid and
mutates the source-world resource. Rendering code usually reads or takes data
and stores independent render-world state rather than retaining aliases.

## Constraints

- The destination app must be running inside `App::extract()` so its temporary
  `ExtractedWorld` resource exists.
- Deferred parameters are rejected. `Extract<Commands>` and
  `Extract<Deferred<...>>` throw during system initialization.
- Extracted and sub-app-local access belong to different worlds. They may refer
  to the same C++ type without representing the same storage.
- The source-world reference exists only during `App::extract()`. Do not retain
  references or parameter items after the extract system returns.
- `Extract<T>` publicly inherits the fetched `T` item, so its normal operations
  are available directly.

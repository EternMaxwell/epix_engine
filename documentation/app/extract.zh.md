# Extract 提取

[English](extract.md)

`Extract<T>` 让在子 app 中运行的系统从源 World 读取或获取 ECS 系统参数。
渲染使用这个临时源 World 代理，将主 World 的状态转为渲染侧独立持有的数据。

## 组件与资源提取插件

`epix.extract`（头文件 `<epix/extract.hpp>`）只依赖 App 和 ECS。先在**目标 app**
上添加 `ExtractPlugin`，再在同一个 app 上添加各输出的提取插件：

```cpp
// 源 World 中的 Position 和 SceneSettings 是可复制的值；
// PositionSnapshot 属于目标 World。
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

模板参数是**目标类型**。默认 trait 在首次发布时从源 World 中的同类型组件或资源
复制构造输出；对已有输出则在源 `Ref<Out>` / `Res<Out>` 为新增或已修改时执行
复制赋值。自定义 trait 必须同时提供 `extract` 和 `sync`，遵守 `extract_component`
或 `extract_resource` 所检查的约定。

- 组件 trait 需完整定义只读查询数据 `Source`（例如 `const T&` 或 `Ref<T>`）、
  稳定成员资格 `Filter`（不是每轮运行的 `Added` / `Modified` 筛选）和只读系统
  参数 `Param`；继承 `ExtractComponentBase` 可获得默认 `Filter = ecs::Filter<>`
  和 `Param = std::tuple<>`（当 `Param` 为 `std::tuple<>` 时，hook 也可省略
  `param` 参数）。资源 trait 定义一个只读 `Param`，可组合资源及查询。hook
  接收去除引用后再加 `const&` 的 `const QueryData<Source>::Item&`（即
  `const QueryItem<Source>&`）与 `const SystemParam<Param>::Item&`；例如
  `Param` 为 `Context&` 时，两个 hook 都接收 `const Context&`。
- 只有目标输出不存在时，插件才调用 `extract`；它按值返回独立拥有数据的 `Out`。
  `sync` 返回 `void`，原位更新已有输出，并在需要时自行控制变更跳过。插件以
  可写包装器的左值调用 `sync`（组件用 `Mut<Out>`，资源用 `ResMut<Out>`）。通过
  `get()` 读取、用 `get_mut()` 写入，可以避免把无变化的操作标记成修改。hook 也可以
  接收 `Out&`，但隐式可写转换会在进入时将输出标记为已修改。
- 首次建立组件配对，要求源实体匹配 trait 的查询且其必需参数有效。之后失去
  成员资格或缺少必需参数，会排队撤回相应输出：若同一目标实体上仍有其他
  已提取组件（或在同一应用步骤同时提取了另一个组件），配对与目标实体标识
  会保留，输入恢复后仍在原目标实体上重新创建；当目标实体上的最后一个已提取
  输出被撤回时，该目标实体会在应用边界自动销毁。空的可选参数仍是有效输入，
  会传给 hook。
- `target.extract(source)` 在运行 `ExtractSchedule` 前建立并修复**实体配对**，
  在调度**运行时**同步已有输出。创建和撤回输出是结构命令；默认的末尾应用会
  在 `extract` 返回前发布这些命令。若关闭末尾应用，必须在同一个目标 app 开始
  下一轮提取前应用本轮的延后缓冲区。F 在 Render 的 `Begin` 阶段完成这一步。
  应通过 `target.extract(source)` 提取，而不是直接运行 `ExtractSchedule`：
  提取回调负责维护配对并检查这一边界。不要在上一轮缓冲区还未应用时循环运行提取系统。
  hook 返回后不得保留源参数项或引用。
- 如果 `Schedule::needs_apply_deferred()` 表示应用边界尚未完成，
  `target.extract(source)` 会记录错误，并在修改配对或读取源参数之前跳过本轮；
  不会代为应用旧缓冲区。运行过的延后系统即使没有排入命令，也可能仍需完成应用
  边界，例如调度在末尾应用前异常中断。若应用失败，应先重试并成功执行
  `Schedule::apply_deferred`，再进行下一轮提取。这个 O(1) 状态供调度操作完成
  或抛出异常后查询，不用于实时观察执行中的操作；它只追踪调度中的生产者，
  不检查任一 World 自己的队列。

### 读取实体配对

`Query<TargetEntities>` 的 item 就是 `TargetEntities`，`Query<SourceEntity>` 的
item 就是 `SourceEntity`。两者都只读，配对存储由 Extract 私有管理。在 source 上，
`TargetEntities::get(WorldId)` 查一个 target，`entries()` 列出全部配对。这个 item 和它的
span 都借用存储；如果要跨结构变化保留配对，应复制需要的条目。在 target 上，
`SourceEntity` 按值保存来源的 WorldId 和 Entity，可以直接用作 map 的 key。
使用 `Opt<TargetEntities>` 可让未配对的 source 也参与查询。同一个源实体可以提取到多个
目标 World；每个目标 app 的提取调度绑定到其第一次使用的源 World。移动 app
不会改变其 World ID。

Extract 系统可以读取配对的两端，即使延后发布的输出尚不可见：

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
            // 即使提取输出还未发布，也能用 peer->id() 识别源实体。
        }
    }
}
```

不带包装的 `WorldId` 是目标 World ID；如需源 World ID，使用 `Extract<WorldId>`。

清空或销毁源实体后，各旧目标实体会在其各自的下一次提取边界被回收。清空 target
时，被清空的实体继续存活，但不再属于 Extract；若仍需提取，Extract 会建立新的目标实体。销毁目标实体只会使
对应目标 World 的条目失效；如果边界上仍有提取器匹配且参数有效，就会建立新配对。
旧 ID 不会指向复用同一索引的新一代实体。当配对目标实体上的最后一个已提取输出被
撤回时，该目标实体会在应用边界自动销毁并清理 `TargetEntities` 条目；仅撤回其中
一个输出而保留其他输出（或在同一应用步骤中切换组件），或在源端仍匹配时直接在目标
World 移除输出组件，都会保留配对。如果处理 detach 通知时 observer 抛错，Extract
会保留当前通知和本批剩余通知，在下一次同步时继续；已处理成功的通知不会重放。

## 设置自定义子 app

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

`App::extract(source_app)` 在目标 World 中临时插入 `ExtractedWorld`，调用已配置的
提取函数，然后移除临时资源。以流水线运行子 app 的 runner 会在同步边界调用它。

如果回调抛出异常，`App::extract` 会记录异常，移除临时资源后正常返回。内置渲染器
会在 `render::Render` 目标 app 上安装 `ExtractPlugin`。

## 使用 `Extract<T>`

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

`Extract<Query<...>>` 读取源 World；未包装的 `ResMut<ExtractedSprites>` 访问子 app
的 World。资源、事件以及其他非延后型系统参数也可采用同样的方式。`Extract<T>`
保留被包装参数的可写性：`Extract<ResMut<T>>` 是合法参数，会修改源 World 的资源。
渲染代码通常读取或取走数据，并保存独立的渲染侧状态，而不是保留源数据的别名。

## 限制

- 系统必须在目标 app 的 `App::extract()` 调用期间运行，此时才存在临时的
  `ExtractedWorld` 资源。
- 不支持延后参数。`Extract<Commands>` 和 `Extract<Deferred<...>>` 会在系统
  初始化时抛出异常。
- 源 World 与子 app 本地使用不同的访问集合；即使 C++ 类型相同，也不代表两端
  使用同一份存储。
- 源 World 引用仅在 `App::extract()` 执行期间有效。提取系统返回后，不要保留
  引用或系统参数项。
- `Extract<T>` 公开继承从源 World 获取的 `T` 参数项，可以直接使用其常规操作。

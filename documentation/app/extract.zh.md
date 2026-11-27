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
struct Position { float x; bool enabled = true; };
struct PositionSnapshot { float x; };
struct SceneSettings { int quality; };

template <>
struct epix::extract::ExtractComponent<PositionSnapshot>
    : epix::extract::ExtractComponentBase {
    using Source = epix::ecs::Ref<Position>;

    static std::optional<PositionSnapshot> extract(const epix::ecs::QueryItem<Source>& source) {
        if (!source->enabled) return std::nullopt;
        return PositionSnapshot{source->x};
    }

    static std::expected<void, epix::extract::Remove> sync(
        epix::ecs::Mut<PositionSnapshot> target, const epix::ecs::QueryItem<Source>& source) {
        if (!source->enabled) return std::unexpected(epix::extract::Remove{});
        if (target.get().x != source->x) target.get_mut().x = source->x;
        return {};
    }
};

static_assert(epix::extract::extract_component<PositionSnapshot>);
static_assert(epix::extract::extract_resource<SceneSettings>);

void add_extraction(epix::app::App& source, epix::app::App& target) {
    target.add_plugins(epix::extract::ExtractPlugin{},
                       epix::extract::ExtractComponentPlugin<PositionSnapshot>{},
                       epix::extract::ExtractResourcePlugin<SceneSettings>{});
    const auto world = target.world().id();
    source.world_mut().spawn(epix::extract::SyncToWorld{world}, Position{1.f});
}
```

模板参数是**目标类型**。默认 trait 在首次发布时从源 World 中的同类型组件或资源
复制构造输出。对已有输出，源端新增或修改，或 ECS 检测到目标端修改时，都会从源端
复制赋值。两端都修改时，以源端为准。自定义 trait 必须同时提供 `extract` 和
`sync`，遵守 `extract_component` 或 `extract_resource` 所检查的约定。

已有输出且仍匹配时，即使源数据没变，也会调用 `sync`。如果同一个输出既包含源端
负责同步的字段，也包含目标端自己维护的状态，可以在自定义 trait 的 `sync` 中更新
前者并保留后者。

- 组件 trait 需完整定义只读查询数据 `Source`（例如 `const T&` 或 `Ref<T>`）、
  稳定成员资格 `Filter`（不是每轮运行的 `Added` / `Modified` 筛选）和只读系统
  参数 `Param`；继承 `ExtractComponentBase` 可获得默认 `Filter = ecs::Filter<>`
  和 `Param = std::tuple<>`（当 `Param` 为 `std::tuple<>` 时，hook 也可省略
  `param` 参数）。资源 trait 定义一个只读 `Param`，可组合资源及查询。hook
  接收去除引用后再加 `const&` 的 `const QueryData<Source>::Item&`（即
  `const QueryItem<Source>&`）与 `const SystemParam<Param>::Item&`；例如
  `Param` 为 `Context&` 时，两个 hook 都接收 `const Context&`。
- source 匹配、target 没有输出时，`extract` 返回 `std::optional<Out>`：有值就排队插入，
  `nullopt` 则保持缺席。下次匹配时会再次调用，即使 source 没变。
  已有输出时，`sync` 返回 `std::expected<void, epix::extract::Remove>`：成功则保留，
  `std::unexpected(epix::extract::Remove{})` 则排队移除，不记错误。如果只是暂时缺数据，
  想保留旧值，直接返回成功即可。资源 trait 仍由 `extract` 返回 `Out`，`sync` 返回 `void`。插件以
  可写包装器的左值调用 `sync`（组件用 `Mut<Out>`，资源用 `ResMut<Out>`）。通过
  `get()` 读取、用 `get_mut()` 写入，可以避免把无变化的操作标记成修改。hook 也可以
  接收 `Out&`，但隐式可写转换会在进入时将输出标记为已修改。
- 源 entity 通过 `SyncToWorld{target.world().id()}` 选择一个目标。marker 存在即可建对，
  不要求任何 extractor 匹配。Source、Filter 或必需 Param 失效时，只撤回该 trait
  曾发布或同步的输出。从未匹配过的 peer 上，手工插入的 `Out` 会保留；一旦匹配，
  已有的 `Out` 同样交给 `sync`。跳过和撤回都不会销毁 peer 或影响它的其他组件。
  Resource 提取和自定义 `app::Extract<T>` 不受 marker 限制。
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

`TargetEntity`（source 侧）与 `SourceEntity`（target 侧）是只读 QueryData。
两者按值返回，均通过 `.world()` 和 `.id()` 读取实际配对。marker 表达意图，配对在同步时建立。
如果希望用户添加某个 component 后自动参与同步，可以在 source 注册 required component：

```cpp
struct Renderable {};
void setup(epix::app::App& source, epix::app::App& target) {
    const auto world = target.world().id();
    source.world_mut().register_required_components_with<Renderable>(
        [world] { return epix::extract::SyncToWorld{world}; });
    auto e = source.world_mut().spawn(Renderable{}, Position{2.f}).id();
    auto logic = source.world_mut().spawn(Position{3.f}).id();
    target.extract(source);
    // 只有 e 建立配对；普通 source Query 仍可访问两者。
}

void read_pairs(epix::ecs::WorldId world,
    epix::app::Extract<epix::ecs::Query<epix::extract::TargetEntity>> sources,
    epix::ecs::Query<epix::extract::SourceEntity> targets) {
    for (auto link : sources.iter()) {
        if (link.world() != world) continue;
        auto peer = targets.get(link.id());
        // peer->world() and peer->id() identify the source.
    }
}
```

通过 `entity.insert(SyncToWorld{other_id})` 更换目标，不要对已存储的 marker 原位赋值：
变更通知来自 component hook。新目标可以先创建 peer，旧目标在自己的同步边界才清理；
旧通知不会清除新配对。移除 marker、clear 或 despawn 源实体会解除配对。直接 clear
目标实体会留下无配对的空实体；如果 marker 仍指向它所在的 World，下次同步会创建新 peer。
若 observer 抛错，尚未处理完的 detach 通知会在下一次同步重试。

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

# JNI 基建

[返回基建总览](../infrastructure.md)

主要头文件：`<java/ref.h>`、`<java/class.h>`、`<java/string.h>`、`<java/array.h>`、`<java/buffer.h>`、`<java/opaque_ptr.h>`、`<java/entry.h>`。

JNI 边界依赖 `ysm-java`。

JNI 胶合遵循[Java 符号依赖原则](../development_guide.md#java-符号依赖)。entry 声明、描述符和注册绑定使用 Java 符号。JNI 自带的 string、array 和 direct buffer 操作用于交付载体，存储提交点的同步回调见下文。

## 引用、字符串与 class

| 入口 | 契约 |
| --- | --- |
| `Ref<T>` / `LocalRef(env, obj)` | RAII local reference；绑定创建它的 `JNIEnv_*`，不得跨线程或 native frame 保存 |
| `DummyRef(obj)` | 不删除引用，生命周期仍由调用方管理 |
| `FindClass` | 使用项目 class lookup 并返回 status |
| `U8ToStr` / `StrToU8` / `StrToPath` / `PathToStr` | Java 字符串与 native UTF-8/path 转换 |

项目没有通用 global-reference wrapper；跨线程或 frame 持有 Java 对象需要专用 owner。

## 数组与 buffer

`ObjectArray` 创建对象数组。`Read*Array`、`Write*Array` 和 `*Array` 覆盖 JNI primitive array，并校验 offset/range。

- 连续且元素表示兼容的范围直接使用 region API。需要转换元素时，默认的 `kSafe = false` 可使用 `GetPrimitiveArrayCritical`。pin 期间不得调用 JNI 或阻塞。
- `kSafe = true` 使用 region API 和 native 临时副本。
- `Critical*Array<kReadOnly>` / `CriticalBuffer<kReadOnly>` 是 move-only RAII；只读实例以 `JNI_ABORT` 释放。

压缩、解压、大块哈希、图像探测与解码、旧版导入和音频归一化用 `GetDirectBuffer` 借用 direct `ByteBuffer`。JNI 按 capacity 读取，Java 必须传入只覆盖有效范围的切片并保活 owner。长操作持有 critical array 会延迟 JVM 回收堆内存。Blake3 的小数组入口最多用 region 读取 4096 字节到栈上，固定长度摘要也使用 region。

`BufferInput<kReadOnly, kSafe>` 统一读取 `byte[]` 与 direct buffer。Java 用 `BufferArgument.packInput()` 提供对象和 flags；native 测试可用 `BufferInputFlags::pack(size, offset, type)`，并处理其 status。`Get` 的可选 `required` 参数检查最小长度，不会把 view 截断成该长度。

| 输入 | `kSafe` | 存储与写入效果 |
| --- | --- | --- |
| `byte[]` | `false` | 持有 critical array；`kReadOnly = false` 在释放时提交修改，`true` 以 `JNI_ABORT` 释放且调用方不得写入 |
| `byte[]` | `true` | 复制到 native cache；即使 `kReadOnly = false` 也没有自动回写，不能用于原地修改 Java 数组 |
| direct buffer | 任意 | 直接借用原 backing；可写使用会立即修改原内存，`kSafe` 不增加副本或生命周期保障 |

`kReadOnly` 是调用方必须遵守的访问契约，不能假定所有 view 转换都强制只读。需要 safe 数组写回时显式调用 `WriteByteArray<true>`；direct 输入使用期间原始 Java owner 必须保持可达。

`BufferOutput<kSafe>::Create()` 创建固定长度输出，填满有效范围后用 `release()` 取得 Java 对象。`TryMoveToOutput(env, std::move(buffer), type)` 接管 native buffer：array 输出复制 bytes，direct 输出成功后移交 allocation；`CopyToOutput` 保留输入所有权。只有配套 `NativeHeapBuffer` owner/cleaner 的 API 才能接收 owning direct 输出。

`release()` 和输出 helper 的 JNI 对象创建可能返回 `nullptr`，`StatusOr<jobject>::ok()` 不能替代非空检查；pending Java exception 仍由 JVM 传播。`TryMoveToOutput` 的 direct 分支在非空且没有 pending exception 后才移交 allocation，失败时仍由 RAII 释放。Java 用 `NativeHeapBuffer.adopt` 检查并立即接管 owning 输出，wrapper 分配和 Cleaner 注册失败也释放同一 allocation。

下面是配套的复制入口示例；安全输入模式允许在复制期间使用一般 native 能力，且在创建 Java 输出前结束输入作用域。

```cpp
#include <java/buffer.h>
#include <java/entry.h>

namespace ysm {
YSM_JNI_ENTRY(
    "Lcom/example/NativeCopyExample;nCopy(Ljava/lang/Object;J)Ljava/lang/Object;",
    (source, flags)) {
    BufferManaged output;
    {
        YSM_DECLARE_OR_RETURN(
            input, (java::BufferInput<true, true>::Get(env, source, flags)));
        output.CopyFrom(input);
    }
    return java::TryMoveToOutput(
        env, std::move(output), java::BufferType::kDirect);
}
}  // namespace ysm
```

```java
package com.example;

import com.elfmcys.ysm.buffer.UniBuffer;
import com.elfmcys.ysm.buffer.annotation.Owned;
import com.elfmcys.ysm.natives.buffer.BufferArgument;
import java.lang.ref.Reference;

public final class NativeCopyExample {
    @Owned
    public static UniBuffer copy(UniBuffer source) {
        try {
            var input = BufferArgument.packInput(source);
            var output = nCopy(input.obj(), input.flags());
            if (output == null) {
                throw new IllegalStateException("Native copy failed");
            }
            return BufferArgument.unpackOutput(output);
        } finally {
            Reference.reachabilityFence(source);
        }
    }

    private static native Object nCopy(Object source, long flags);
}
```

示例假定 native 库已加载、entry 已绑定；`unpackOutput` 只能接管配套入口返回的 owning base buffer，不能用于任意 direct slice。

## Native handle

`MakeOpaquePtr<T>` 将 `shared_ptr<T>` 放入 `jlong` handle；`ShareOpaquePtr` 复制共享所有权；`CastOpaquePtr<T>` 返回其中的引用；`AcquireOpaquePtr<T>` 返回一份 shared pointer。

每个 create/share 必须对应一次 `DestroyOpaquePtr`。异步工作在 handle 销毁前调用 `AcquireOpaquePtr`；handle 不提供 `T` 的线程安全性。

通用取消使用 [core 取消状态](cancellation.md)。Java `NativeCancellation.borrow` 保护原 handle 的读取窗口；entry 在窗口内获取共享保留。关闭等待 Java 借用结束，不等待已经独立保留状态的 native 消费者。

`CastOpaquePtr<T>` 的结果是 `StatusOr<reference_wrapper<shared_ptr<T>>>`，用 `YSM_DECLARE_OR_RETURN` 解包后借用 handle 内的 shared pointer；显式拷贝或 `AcquireOpaquePtr<T>` 才取得独立副本。

几何 bake 和缓存读取允许 Java 随结果传入 `Runnable`。Native 把全局引用保存在几何的共享 deleter 中，该回调只保留诊断归属和资源名。最后一份引用释放 backing 后，deleter 取得当前 JNI 线程的环境，执行回调并释放全局引用。渲染状态替换几何时，旧引用的释放发生在临界数组解除 pin 之后。

几何烘焙和物理资产创建共用 [`DeliverAssetHandle`](../../modules/lib-jni/src/asset_result.h)。`Status` 拒绝时，将原因写入调用方本次借出的单元素 `byte[][]`，骨名沿用 Protobuf 的标准 UTF-8。已有 pending exception 时直接交回 JVM。零句柄仍表示失败，即使 JNI 兜底路径没有交付文本。原始状态继续返回给 JNI 入口供 native 内部调试。Java 从返回参数取得原因，独立决定是否输出。

### 存储业务对象与结果

`PlayerData`、`CacheCatalog` 和 `CacheRemote` 等存储能力提供业务操作及完整值，公开声明与 SQLite 隔离。Java owner 串行化同一对象的调用和关闭，native 私有实现拥有连接与复用语句。通用取消借用覆盖同步 entry。协调器恢复与释放使用独立的无取消上下文。

每个 JNI 数据库句柄分别保留请求区和回复区，关闭时一起释放。两个方向独立增长，回复扩容不会使 Java 缓存的请求地址失效。请求区由 `nReserveRequest` 按需分配，Java 在首次非空请求和扩容时获取直接视图，并在同一对象的同步窗口内复用视图与 Quickbuf 写入器。扩容前先丢弃旧视图，避免异常路径复用失效地址。

请求只传本次编码的字节数，native 校验长度后直接解析请求区，零长度表示空消息，容量内的尾部字节无效。玩家 UUID 通过两个 `long` 传递，SQLite 仍保存网络字节序的 16 字节值。

普通操作直接借出包含业务结果、失败类别、事务阶段和行数据的 `StorageReply`。即使结果为空也显式传递行数，避免在事务阶段之后截断的回复被误认成空页。Java 必须在同步窗口内解码为独立值。下一次操作或关闭即可使回复视图失效。

按位置返回的批量查找保留重复键和缺失位置，避免用结果数量推断命中关系。文件编号预留允许返回短页，调用方只能消费实际返回的编号。批量写入即使需要多条 SQL 也仅交付一个事务状态，单项没有独立的重试资格。

打开前建立句柄，即使打开失败也能通过 `nOpenReply` 借出拒绝原因。返回前由 native RAII 负责清理，Java 接管后若构造、解码或接纳失败则立即释放句柄。

数据库操作结束后、构造回复前记录事务阶段。编码或借用失败时可经 `nFailurePhase` 补取一次，已借出的回复无法解码时也适用。上一次成功交付的阶段不能用于推断下一次调用的结果。若提交报错且连接已退出事务，SQLite 的 autocommit 状态可能无法区分提交和回滚，此时返回未知。SQLite 扩展码与原始诊断只进入 native 日志。

[生成脚本](../../modules/proto/generate_storage.py) 接受 Protobuf 源根目录及 `--protoc`、`--plugin` 路径，使用 `--check` 可比对已提交的消息头与枚举头。存储层直接使用生成的枚举，JNI 标量也采用同一套编号。数据库角色、产物种类和烘焙种类的编号已持久化，不能随声明顺序变化。结构反射采用成员顺序作为字段号，生成插件会丢弃原始编号。生成和检查均核对扁平消息的字段名、编号与反射顺序，新增字段需按连续编号追加。

打开入口借用 Java 传入的可空 `IntConsumer`。仅由实际创建方在 schema 提交后同步调用 `accept(int)`，参数为持久化角色码。之后才配置 journal mode 并返回打开结果。回调负责诊断，抛出的异常在 JNI 边界清除。Java 引用、方法句柄和 `JNIEnv` 的借用限于本次打开。

## Native entry 注册

```cpp
YSM_JNI_ENTRY(
    "Lcom/example/NativeApi;nSize(Ljava/lang/Object;J)J",
    (input, flags), jlong{-1}) {
    YSM_DECLARE_OR_RETURN(
        buffer, java::BufferInput<true>::Get(env, input, flags));
    return static_cast<jlong>(buffer.size());
}
```

- descriptor 使用 Minecraft 模组 Mixin 的 method desc 格式：`L<class>;nMethod(args)return`。方法名以 `n` 开头；参数数量和 JNI 类型在编译期校验。
- `V` / `Z` 实现返回 `absl::Status`；其他返回类型使用 `absl::StatusOr<JNI type>`。
- status 或异常由 entry 转为日志和 fallback，不会自动抛出 Java exception。
- entry 由 registrar 收集，并在 `BindEntry` 阶段统一注册。

设备分类同样通过 `NativeRuntime` 与 `YSM_JNI_ENTRY` 进入，不在配置类建立 native 旁路。其 `jlong` 输入为最大堆 byte 值，失败 fallback 由 Java 门面解释；Java 缓存一次结果。

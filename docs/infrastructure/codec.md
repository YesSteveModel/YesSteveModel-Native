# Codec 基建

[返回基建总览](../infrastructure.md)

主要头文件：`<codec/blake3.h>`、`<codec/base64.h>`、`<codec/hex.h>`、`<codec/zstd.h>`、`<codec/zlib.h>`、`<codec/image.h>`、`<codec/archive.h>`、`<codec/audio.h>`、`<codec/java_random.h>`。

codec API 读取 `BufferViewR`，写入调用方 buffer 或 `BufferManaged`。输出 buffer 必须按实际写入长度截断。

## 哈希与文本编码

- `Blake3Hasher` 支持分段 `Update`、32-byte `Finalize` 和 `Reset`；一次性输入使用 `Blake3Hash`。
- `Base64Encode/Decode` 使用 `OutputMaxSize` 分配；空输入写入 0 byte。
- `HexEncode/Decode` 使用精确 `OutputSize`；decode 拒绝奇数长度和非法字符。

## 压缩

- `ZstdGetCompressMaxSize` 返回压缩上界；`ZstdCompress` 返回实际长度并校验 level。
- `ZstdDecompress(input, BufferManaged&)` 自动增长但不超过 256 MiB。
- fixed-buffer zstd/zlib 变体要求调用方提供足够容量。

解压成功不表示内容完整；不可信数据还需校验预期尺寸或 hash。

## 图片

`ImageProbe` 从自描述媒体取得格式、完整的 `uint32_t` 宽高、帧数和动画标记。调用方对不可变源字节及其探测结果应用自身的帧数和尺寸限制，再提供足够的 RGBA8 输出空间调用 `ImageDecode`。裸 RGBA 使用调用方提供的尺寸和精确字节长度。

探测和解码以 `DataLoss` 表示已确认的媒体拒绝，以 `ResourceExhausted` 表示底层明确报告的内存不足。参数、目标缓冲区、运行环境和归因不明的错误属于操作失败。分类依据下表列出的底层接口。

| 格式 | 分类依据 |
| --- | --- |
| PNG | libspng 报告的无效头、块、校验和、截断和行过滤器属于媒体拒绝。上下文分配或 `SPNG_EMEM` 属于资源不足。`SPNG_EIDAT_STREAM` 与 `SPNG_EZLIB` 可能来自压缩数据错误或 zlib 分配失败，按操作失败处理。 |
| JPEG | TurboJPEG 上下文创建失败属于资源不足。其头读取和像素解码的失败返回值合并了多种原因，按操作失败处理。 |
| WebP | libwebp 的头探测能区分坏头、截断与接口失败。像素解码返回空指针时按操作失败处理。 |
| AVIF | libavif 的结构、尺寸冲突和截断错误属于媒体拒绝。明确的分配失败属于资源不足。AV1 后端的一般解码失败按操作失败处理。 |
| ZTX | zstd 明确报告的无效帧属于媒体拒绝。解压成功但长度与像素声明不符也属于媒体拒绝。 |

JNI 探测和解码返回 `1` 表示成功、`2` 表示确定性媒体拒绝、`3` 表示操作失败。JNI 框架默认值 `0` 也表示操作失败。探测成功时同步写入调用方的 `int[4]`，依次为宽度、高度、格式 ID 和动画标记。宽高保留无符号位模式，调用方在转为可分配尺寸前应用用途限制。

`ImageEncodeLossy` 与 `ImageEncodeLossless` 返回拥有完整制品的 `EncodedImage`，其中 `bytes.size()` 是实际编码长度。

具体 decoder/encoder 供格式门面实现和测试使用；普通调用方不直接选择平台 codec。

## 归档

`codec::Archive<Zip>` / `codec::Archive<SevenZip>` 提供 `Ok`、`Files`、`Directories`、路径查询和 `Extract`。构造后先检查 `Ok()`；entry 和目录 view 不得超出 archive 生命周期。

`Entries()` 返回原始完整文件成员表，不应用 VFS 根折叠。每个 entry 保留名称、大小和可选 CRC；缺 CRC 不表示 CRC 为零。构造传播目录读取错误，并拒绝无法唯一映射到 tree 的成员。ZIP 文件构造只读取目录，成员解码延迟到首次 `Extract`。可选的 caller-owned `ArchiveTrace` 记录实际请求区间与目录／成员解码次数；关闭 archive 前保活该观察器。

用 `BufferViewR` 构造时借用输入 backing，调用方必须保活且不修改这段 bytes，直到 archive 销毁；路径构造由 archive 管理文件访问。`Extract` 写入调用方的 `BufferManaged`，输出由调用方拥有。

目录树会反复折叠“没有直接文件且只有一个子目录”的根节点。枚举和字符串查询相对折叠后的根；entry 的 `FullName()` 仍是包内完整名称。例如包中仅有：

```text
bundle/model/geometry.json
bundle/model/textures/main.png
```

此时 `Files()` 枚举 `geometry.json`，`Directories()` 枚举 `textures`；查询使用 `geometry.json` 或 `textures/main.png`，对应 entry 的 `FullName()` 仍带 `bundle/model/`。不要把 `FullName()` 原样当作折叠后的查询路径。

entry 名称是不可信路径。写入文件系统前拒绝绝对路径、`..`、平台分隔符绕过和目标目录逃逸。

## 音频与兼容工具

Ogg/Opus 的输入、输出和结束协议见[Opus 流解码](opus.md)，生成期 inspect、R/T 候选与验证见[音频规范化](audio-normalization.md)。`JavaRandom` 仅用于复现 Java `Random` 序列，不是密码学 RNG。

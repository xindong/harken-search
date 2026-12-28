# Hub 安装清单：测试样例和用法

Harken Search 和 Harken Hub 用同一份样例测试 `search-manifest.json`。Hub 仓把这个文件夹原样复制过去即可，不要另外做一份。

> **清单格式还是候选版。** 定义字段的发布规则还没有拿到，字段沿用 Harken Hub 现有的发布清单，只新增了 `status`。规则确认前，不要按这份样例定稿，也不要用它正式发布。

测试密钥由 `make_samples.py` 里一句公开的话算出来，任何人都能用它签名。**正式发布的 Hub 不能信任这把公钥。**

## 样例文件

核对时把当前时间固定为 `2027-01-10T12:00:00Z`，这时四份清单都没有过期。

| 文件 | 内容 | 应有的结果 |
| --- | --- | --- |
| `public-key.json` | 测试公钥 | 用来核对下面四份清单 |
| `sample-package.bin` | 代替安装包的小文件，没有代码签名，不能运行 | 大小和 SHA-256 与序号 1、2 的清单一致；改动任何一个字节都要拒绝 |
| `search-manifest.json` | 序号 1，首次发布 | 通过 |
| `search-manifest.renewed.json` | 序号 2，同一个安装包续签 | 通过；收到它以后，再收到序号 1 要拒绝 |
| `search-manifest.disabled.json` | 序号 3，停用 | 签名有效，但不能安装 |
| `search-manifest.same-sequence.json` | 序号也是 1，换成了另一个安装包 | 收到过 `search-manifest.json` 以后要拒绝 |

改了清单格式后，在 Harken Search 仓库根目录运行 `python tests/fixtures/hub_install_manifest/make_samples.py` 重新生成。这个脚本要用到本仓库的工具，在 Hub 仓里不能运行。

## 候选格式

外层有三个字段：`algorithm` 固定为 `ed25519`，`payloadBase64` 是清单内容，`signatureBase64` 是签名。签名针对 `payloadBase64` 解码后的原始字节，所以要先验签，再解析内容。

清单内容是一段 JSON，多字段或少字段都算无效：

| 字段 | 内容 | 停用后 |
| --- | --- | --- |
| `product`、`channel`、`platform`、`architecture` | 固定为 `HarkenSearch`、`stable`、`windows`、`x64` | 保留 |
| `version` | 软件版本，例如 `1.2.3`，和安装包里写的版本一致 | 保留 |
| `buildId` | 构建所用的完整提交号 | 保留 |
| `status` | `active` 表示可以安装，`disabled` 表示已停用 | `disabled` |
| `releaseSequence` | 从 1 开始的整数，发布、续签和停用都要用更大的序号 | 新序号 |
| `publishedAt`、`expiresAt` | 签发和到期时间，写成 `2026-12-28T00:00:00Z` | 新时间 |
| `packageUrl` | 安装包的 HTTPS 下载地址，文件名必须是 `HarkenSearch-<version>-win-x64-setup.exe` | 去掉 |
| `packageSize`、`sha256` | 安装包的字节数和小写 SHA-256 | 去掉 |

停用后的清单不带安装包信息，这样不认识 `status` 的旧版 Hub 也装不了。

还等发布规则确认的有：`product` 和 `buildId` 的取值、停用的写法、续签是否换新序号、有效天数、下载地址写一个还是多个、要不要写入代码签名的公司名称。

## 发布时怎么用

在 Windows 上运行。签名私钥只从环境变量 `HARKEN_HUB_MANIFEST_SIGNING_KEY_B64` 读取，内容是 32 字节密钥的 Base64，不要写进命令、文件或日志。

```powershell
$tool = "tools/hub_install_manifest.py"
$key = "--public-key", "<公钥 Base64>"
$package = "--package", "<setup.exe 路径>", "--signer", "X.D. Network Inc."

# 发布新版本。线上还没有清单时，把 --previous 和文件名换成 --first-release
python $tool generate @key @package --version 1.2.3 --build-id <完整提交号> --package-url <下载地址> --valid-days <天数> --previous online.json --output search-manifest.json

# 续签：安装包不变，只延长有效期
python $tool renew @key @package --valid-days <天数> --previous online.json --output search-manifest.json

# 停用：之后要恢复安装，用 generate 重新发布
python $tool disable @key --valid-days <天数> --previous online.json --output search-manifest.json

# 上传后读回来，和刚生成的那份比：读到的还是旧清单就不会通过
python $tool verify @key @package --manifest downloaded.json --previous search-manifest.json

# 停用后读回来核对
python $tool verify @key --manifest downloaded.json --previous search-manifest.json --status disabled
```

- `online.json` 是动手之前线上那份清单。每次都要从线上取最新的一份，序号才不会用重。
- 安装包必须已经完成代码签名并带时间戳，公司名称和版本都要一致。先签代码，再生成清单。
- 成功时退出码为 0，并输出清单内容。没有通过时退出码为 1，错误输出里有固定的代码和原因，例如 `未通过 [package_unsigned]：安装包没有代码签名。`，这时不会改动 `--output` 指向的文件。参数写错时退出码为 2。
- 中途失败要重试时，加上 `--sequence` 和 `--published-at`，填第一次用的序号和签发时间，会得到完全相同的文件。
- 输出是 UTF-8。要在 Windows PowerShell 里保存输出，先运行 `[Console]::OutputEncoding = [Text.Encoding]::UTF8`，否则中文会乱码。

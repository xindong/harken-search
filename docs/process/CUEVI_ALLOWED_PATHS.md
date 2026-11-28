# Cuevi 路径守卫

在 `cuevi/<卡号>` 分支提交前，以及同仓分支向 `qa/current` 发起 PR 时，用同一个脚本检查卡片允许改动的文件。不适用于旧命名分支或外部 fork；这是防止误改范围的检查，不替代 GitHub 权限或评审。

## 路径声明

把卡片确认的负责角色和范围写入本地 `.cuevi/allowed-paths.json`（不要提交）。先用 `git check-ignore .cuevi/allowed-paths.json` 确认可忽略；新克隆如未忽略，补到本机仓库排除列表。文件用仓库相对路径；目录必须以 `/` 结尾，不支持通配符。

```json
{
  "role": "developer",
  "allowedPaths": ["src/Example.cpp", "tests/example/"]
}
```

本地检查：

```powershell
git fetch origin qa/current
python tools/check_allowed_paths.py
```

脚本拒绝越界提交、暂存改动、未暂存改动和未忽略的新文件；改名时源和目标都要在范围内。退出码 `0` 表示通过，`1` 表示越界，`2` 表示缺声明、基线无效或无法检查。

## 接入提交与 PR

1. 在本机现有 pre-commit 的分支保护和其他检查之后、正常退出之前加下列片段，保留原 hook；不要全局改 `core.hooksPath`。在对应卡目录写好声明。

   ```sh
   case "$(git rev-parse --abbrev-ref HEAD)" in
     cuevi/*) python tools/check_allowed_paths.py --pre-commit || exit $? ;;
   esac
   ```

2. 仓库维护者把同一份卡片声明写进 GitHub Actions 仓库变量 `CUEVI_ALLOWED_PATHS`，键为完整分支名。不要把 PR 正文或候选提交中的配置当成已批准声明。变量缺失、该分支未登记或格式不对时，检查失败。

   ```json
   {
     "cuevi/TASK-example": {
       "role": "developer",
       "allowedPaths": ["src/Example.cpp", "tests/example/"]
     }
   }
   ```

3. 在 PR 的必检项 `Harken Search / checks` 中查看 `Check Cuevi card paths`。越界或缺声明会使这项必检失败；非适用的 PR 跳过此步骤，不改变原有必检。工作流和脚本改动仍需按仓库原有规则审查。

CI 只比较事件记录的 PR 原始头和 `qa/current` 的共同祖先，不比较 GitHub 生成的合并工作区。结果会输出基线提交号；本地可用 `python tools/check_allowed_paths.py --base <提交号>` 在 PR 头复核同一基线，本地还会检查未提交改动。

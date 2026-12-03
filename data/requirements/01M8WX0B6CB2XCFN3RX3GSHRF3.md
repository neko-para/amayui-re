# D3DX mesh 所有权：CreateMeshContainer 成功后释放 loader 引用（每次载入不漏 mesh）

- id: REQ-01M8WX0B6CB2XCFN3RX3GSHRF3
- type: req
- status: open
- parent: REQ-01M7JHSD5MWTB9N8WJC2Y2T69M
- tags: [emulator-lift, graphics, d3dx]

## 一句话

收口 `ID3DXMesh` 的所有权：`CreateMeshContainer` **成功后** loader 要释放自己那份引用（现在不释放 ⇒ 每次载入泄漏
mesh + 状态块 + VB/IB）；夹具要按游戏那样 AddRef，断言"容器析构后引用归零"。

## 现状（2026-12-03 实现 `D3DXLoadMeshHierarchyFromXInMemory` 时的遗留）

- loader 建 mesh（ref=1）→ 交给 guest 的 `CreateMeshContainer`；成功路径**不释放** loader 的引用
  （`src/shims/d3dx9_mesh.cpp` 的 `handleCreateContainerResult`），只在回调失败时释放。
- 游戏侧实测（`.lst`，锚 = EA）：
  - `0x47A292`/`0x47A298`：`pMeshData->pMesh` 存进 `container+0x24`；
  - `0x47A315 test al,0x10` → `0x47A35A` 分支：`0x47A35C..0x47A362` 对 `pMesh` 调 `[vtbl+4]` = **AddRef**
    （本资产有 NORMAL，走这一支）；
  - `0x4792D8`（`sub_4792C0` 容器析构）：对 `container+0x24` 调 `[vtbl+8]` = **Release**。
- ⇒ 计数：1（loader）+1（游戏）=2；容器析构 → 1；loader 那份没人还 ⇒ **永久泄漏一份 mesh**。
  无 Skin 那支还会 `CloneMeshFVF` 换掉 `container+0x24`，原 mesh 同样应还。
- 影响：guest 堆上每载入一份 `.x` 漏一个 mesh 对象 + 状态块 + VB/IB；本作只有 `SAKURA1.X`、通常每场景载一次
  ⇒ 有界小泄漏，**不崩、不影响画面**。

## 要做的

1. **先取证再改**（真 DLL 在回调成功后是否 Release 未直接观察；依据只有游戏侧的 AddRef 纪律）。
2. 成功路径释放 loader 的引用；`duplicateMeshState` / 失败回滚的所有权注释同步。
3. 夹具 `tests/d3dx9_mesh.cpp` 的 `CreateMeshContainer` 桩 **按游戏 AddRef**（现在是拿指针不 AddRef，
   所以测试覆盖不到这条）；断言：桩 AddRef 后 loader Release ⇒ ref=1；再模拟容器析构 Release ⇒ ref=0，
   且 VB/IB 一起回收（`com->find(vb)==false`）。
4. 反例：回调失败 ⇒ loader 自还（已有），保持。

## 依赖 / 阻塞

- **游戏级端到端先等用户构造存档**（2026-12-03 口径：用户先做存档，之后再给复现命令）。
  拿到后第一件事：用现版本跑一遍，确认已经越过 `D3DXLoadMeshHierarchyFromXInMemory`、记录停点/EA，
  并在 loader 里临时打点（载入次数 + mesh refcount），确认游戏确实 AddRef、容器确实 Release 一次。
- 复现要带：命令行（preset / `--install` / `--appdata` / `--max-frames`）、最后几行输出（`stop:` / EA /
  `stop_why` / exit code）、存档或脚本片段。若撞到的是访问违例，先按 `fault @ EA` 定位再谈本单。

## 判据

- `apps/emulator-lift/tests/d3dx9_mesh.cpp#d3dx9/mesh-hierarchy` 增/改断言（见上 3）；
- 改了 C++ 就手工施加一处破坏（去掉成功路径的 Release）⇒ 必须红；还原后绿；
- `pnpm tools lift check` 仍绿；`git diff` 只多本单点名的文件。

## 未做 / 待核

- 真 DLL 的 `GetVertexBuffer` / `GetIndexBuffer` / `GetDevice` 是否 AddRef（当前按"否"；与本单位置无关，但同一族语义）；
- 回调的通用次序 / 失败回滚是否调 `Destroy*`（现为自洽选择）；
- `DrawSubset` 的像素级覆盖（另议，不属本单）。

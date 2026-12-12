# Corona 项目存档（v2）

编辑器只使用 v2 目录格式：`project.json` + `scenes/*.scene.json` + `assets/index.json`。旧 `scene.ini` 项目会被明确拒绝。

```text
MyProject_1/
├─ project.json
├─ scenes/
│  └─ main.scene.json
├─ assets/
│  ├─ index.json
│  └─ objects/
│     └─ <Category>/<sha256前12位>/
└─ .corona/                  # 可选：缓存/事务，不属于项目内容
```

## project.json

```json
{
  "schema": "corona.project/1",
  "id": "…",
  "name": "MyProject_1",
  "startup_scene": "<scene-id>",
  "scenes": [
    {
      "id": "<scene-id>",
      "name": "Main",
      "path": "scenes/main.scene.json"
    }
  ],
  "asset_manifest": "assets/index.json"
}
```

- 场景通过 `id` 引用，不通过路径互相引用。
- `startup_scene` 必须是 `scenes[].id` 之一。
- 所有场景路径必须在项目目录内。

## scenes/<name>.scene.json

```json
{
  "schema": "corona.scene/1",
  "id": "<scene-id>",
  "name": "Main",
  "enabled": true,
  "simulation": false,
  "environment": {
    "sun_direction": [1, 1, 1],
    "sun_intensity": 200,
    "sky_intensity": 300,
    "gravity": [0, -9.8, 0],
    "floor_y": 0,
    "floor_restitution": 0.6,
    "fixed_dt": 0.0166667
  },
  "cameras": [],
  "active_camera_id": "",
  "actors": []
}
```

环境属于场景，因此写在场景文件内部，而不是与场景平级的独立文件/section。

## assets/index.json

```json
{
  "format": "corona_scene_assets",
  "version": 1,
  "bundles": [
    {
      "type": "model",
      "sha256": "…",
      "main": "assets/objects/Models/<sha12>/Wolf.fbx",
      "files": [
        {
          "path": "assets/objects/Models/<sha12>/Wolf.fbx",
          "sha256": "…",
          "size": 12345
        }
      ],
      "dependencies": []
    }
  ]
}
```

- 资产按内容哈希存到 `assets/objects/`，重复资产自动去重；
- 场景 Actor 的 `route` 直接指向 bundle 内的相对路径；
- 加载和保存都会校验路径、大小和哈希。

## 兼容

- 只接受 v2 `project.json` 工程。
- 旧 `scene.ini` / `assets.manifest.json` / `Assets/` 目录会以 `UNSUPPORTED_PROJECT_FORMAT` 明确拒绝，不再读取或迁移。

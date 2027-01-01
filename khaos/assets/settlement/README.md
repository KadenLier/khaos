# Static settlement kit

These are standalone, in-house triangle meshes: 13 building variants and 46 ground items. They are separate from any external scene studies. The inventory in [models.json](models.json) lists each directory, hash, counts and a starting camera (X, Y, Z, yaw, pitch). Each directory contains a single `0.kms` in metres. Use `khaos.static_mesh(bytes, false)` to read it.

```text
blood build gallery.main -o build/gallery.exe
build/gallery.exe --view live khaos/assets/settlement/building/izba 1 10.423632 9.878158 15.00985 0.58 -0.32
```

These are static examples, not a world save. They have approximate vertex colours in place of specialized material controls. There are no map positions, game scripts, collision, interactive items, character rigs or third-party gear. The buildings do not include the game’s separately spawned furniture or personal items. See [the format and viewer documentation](../../../tools/sceneanything/README.md) for details.

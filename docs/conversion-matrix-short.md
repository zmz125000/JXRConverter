# Output Color Space: `auto` vs `preserve`

- **`auto`**: Targets output standards (BT.2020 for PQ/HLG and HDR/scRGB linear JXL; sRGB or Display P3 for SDR and gain-map outputs).
- **`preserve`**: Strictly keeps the input gamut regardless of target (fails if a custom ICC cannot be preserved when rendering pixels).

## Behavior by case

| Input | Output | `auto` | `preserve` (`strict`) |
| --- | --- | --- | --- |
| **sRGB / BT.709 (non-extended SDR)** | SDR / Gain-map | sRGB | sRGB |
| **sRGB / BT.709 (non-extended SDR)** | **PQ / HLG** | **BT.2020** (promoted) | **sRGB** (kept) |
| **Display P3** | SDR / Gain-map | Display P3 | Display P3 |
| **Display P3** | **PQ / HLG** | **BT.2020** (promoted) | **Display P3** (kept) |
| **Display P3** | Linear JXL | Display P3 | Display P3 |
| **BT.2020** | **SDR / Gain-map** | **Display P3** (reduced) | **BT.2020** (kept) |
| **BT.2020** | PQ / HLG | BT.2020 | BT.2020 |
| **BT.2020** | Linear JXL | BT.2020 | BT.2020 |
| **scRGB** | **SDR / Gain-map** | **Display P3** (reduced) | **BT.2020** (kept) |
| **scRGB** | PQ / HLG / Linear JXL | BT.2020 | BT.2020 |
| **Custom ICC** | When pixel rendering is required | Fallback allowed | **Error** (`strict`) |
| **Display P3 / BT.2020** | `jxl-scrgb` | Allowed (converted to BT.709) | **Error** |

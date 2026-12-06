# Tang Nano 4K VGM player

メガドライブ（Genesis）の VGM 曲データを、Sipeed Tang Nano 4K（Gowin GW1NSR-4C）で演奏するプレーヤーです。
FM 音源 YM2612 と PSG（SN76489）は FPGA 上の互換コア（JOTEGO の jt12 / jt89）で、VGM の解釈はチップ内蔵の Cortex-M3 で動かしています。

*A VGM player for the Sipeed Tang Nano 4K: YM2612 (jt12) and SN76489 (jt89) in the FPGA fabric, the VGM command stream on the built-in Cortex-M3, songs from a microSD card, I2S output to a PCM5102A DAC.*

配線・操作・画面は MDX プレーヤー（tangnano4k-mdx-player）と同じです。

## 特長

- 音源のクロックは NTSC メガドライブと同じ（YM2612 7.670454 MHz、SN76489 3.579545 MHz）。27 MHz から 2 つ目の PLL で 15.340909 MHz を作っています
- 出力は YM2612 本来の 53.267 kHz のまま I2S（16 bit、32 fs）で PCM5102A へ。サンプリング周波数の変換はしていません
- M3 は VGM を「レジスタ書き込み＋待ち時間（1/44100 秒単位）」のコマンド列に変換して、FPGA の 1024 段 FIFO に送ります。FPGA がこの列を正確な時間で実行するので、M3 の割り込みの遅れが音に出ません
- YM2612 の DAC（PCM）：データブロック（0x67）、0x8n、0xE0、DAC ストリーム（0x90〜0x95）に対応
- 曲は microSD から HyperRAM（8 MB）へ読み込みながら再生（最大 7.3 MB）
- ループは 2 回、その後 5 秒でフェードアウト
- GD3 タグの曲名を 16 ドットの漢字フォントで表示（`FONT16.FNT` と `UNI2SJIS.TBL` があるとき）。ゲーム名も表示
- ルートと 1 階層下のフォルダの `*.VGM` を再生

## 未対応

- **.vgz（gzip 圧縮）はそのままでは再生できません。** PC で `node tools/unvgz.js <フォルダ>` を実行して .vgm に展開してください
- YM2612 と SN76489 以外のチップ（YM2413、YM2151、SegaPCM など）のコマンドは読み飛ばします
- PAL の曲（YM2612 7.600489 MHz）も NTSC のクロックで鳴らすので、約 0.9 % 高く・速くなります

## ビルド

### FPGA

1. Gowin EDA（V1.9.12.03 で確認）を用意します。
2. EMPU（Cortex-M3）の IP は再配布できないため含めていません。[fpga/empu/README.md](fpga/empu/README.md) の手順で生成してください（MDX プレーヤーと同じ設定です）。
3. `fpga/` ディレクトリで `gw_sh build.tcl` を実行すると `fpga/impl/pnr/tangnano4k_vgm.fs` ができます。

### ファームウェア（Cortex-M3）

Keil MDK（MDK-Lite 5.37 / Arm Compiler 6.18 で確認）で `fw/keil/vgm_player.uvprojx` をビルドすると、`fw/keil/Objects/vgm_player.bin` ができます。
コマンドラインでは `UV4.exe -b fw/keil/vgm_player.uvprojx` です。

### 書き込み

MDX プレーヤーと同じく、Gowin Programmer の MCU モード（CLI では `--run 29`）で `.fs` と `.bin` を書き込みます。

## microSD

```
/                  ← ここに *.VGM を置いても可
/FONT16.FNT        ← 曲名の漢字表示用（sd/FONT16.FNT をコピー）
/UNI2SJIS.TBL      ← GD3 の日本語曲名用（sd/UNI2SJIS.TBL をコピー）
/Sonic/            ← フォルダごとに VGM を置く
    *.VGM
```

## 起動時の確認（UART 115200 bps、ピン 47）

起動すると PSG で「ピポ」と鳴り、UART に `boot sound: ... ms (expect ~400), played ... samples (expect 17640)` と出ます。
FIFO → シーケンサ → SN76489 → ミキサ → I2S の経路全体の確認です。

## レジスタ

FPGA のレジスタは `fpga/rtl/vgm_bus.v` の先頭、コマンド列の形式は `fpga/rtl/snd_core.v` の先頭に書いてあります。

## ライセンス

GNU General Public License v3.0（[LICENSE](LICENSE)）。

同梱している第三者のソースは、それぞれのライセンスに従います。

- `fpga/rtl/jt12/`：[JT12](https://github.com/jotego/jt12)（GPL v3、Jose Tejada）。Gowin 向けの小さな変更を加えています（`LOCAL_PATCHES.txt`）
- `fpga/rtl/jt89/`：[JT89](https://github.com/jotego/jt89)（GPL v3、Jose Tejada）
- `fw/fatfs/`：[FatFs](http://elm-chan.org/fsw/ff/)（ChaN、`fw/fatfs/LICENSE.txt`）
- `sd/FONT16.FNT`：東雲ゴシック 16 ドット太字（パブリックドメイン）を変換したもの
- `sd/UNI2SJIS.TBL`：`tools/gen_uni2sjis.js` で生成（Node の Shift_JIS デコーダから作成）

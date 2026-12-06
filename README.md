# Tang Nano 4K VGM player（YM2151 + PSG + PCM）

VGM 曲データを Sipeed Tang Nano 4K（Gowin GW1NSR-4C）で演奏するプレーヤーです。
FPGA には YM2151（IKAOPM）、SN76489（jt89）、PCM 再生の経路があり、VGM の解釈はチップ内蔵の Cortex-M3 が行います。

- **YM2151 の曲**（X68000、アーケードなど）：そのまま YM2151 で鳴らします。X68000 の ADPCM（OKIM6258）と、セガのアーケード（System 16 / X / Y、アウトランなど）の SegaPCM は M3 で作って PCM の経路で鳴らします
- **YM2612 + SN76489 の曲**（メガドライブ / Genesis）：YM2612 の書き込みを M3 で YM2151 用に変換し、YM2612 の DAC は PCM の経路で、SN76489 は jt89 で鳴らします
- **YM2608 の曲**（PC-8801 サウンドボード 2、PC-9801-86 など）：FM 6 チャンネルを YM2612 と同じ変換で、SSG 3 音とノイズを SN76489（jt89）に置き換え、ADPCM（ADPCM-B、データブロック type 0x81）は M3 で展開して PCM の経路で鳴らします（リズム音源は鳴りません）。PC-8801 標準の YM2203（OPN）も FM 3 チャンネル＋SSG で鳴らします

*A VGM player for the Sipeed Tang Nano 4K: YM2151 (IKAOPM), SN76489 (jt89) and a PCM path in the FPGA fabric; YM2151 songs play natively, YM2612 songs are translated to the YM2151 by the built-in Cortex-M3.*

配線・操作・画面は MDX プレーヤー（tangnano4k-mdx-player）と同じです（[docs/hardware_connections.md](docs/hardware_connections.md)）。
YM2612 を jt12 で鳴らす前の版は [ym2612_jt12/](ym2612_jt12/) にそのまま残してあります（FPGA の容量の都合で YM2151 と同時には載りません）。

## 特長

- 出力は YM2151 本来の 62.5 kHz のまま I2S（16 bit、64 fs）で PCM5102A へ。YM2151、PSG、PCM を FPGA 内でミックスします
- M3 は PendSV で VGM を進めながら 15.625 kHz の PCM（YM2612 の DAC）を作り、チップへの書き込みはその PCM と同じサンプル番号で時刻を合わせて FPGA に送ります
- YM2612 → YM2151 変換（`fw/src/fm.c`）
  - 6 チャンネルを YM2151 の ch 0〜5 に割り当て、オペレータのレジスタ（DT/MUL、TL、KS/AR、AM/DR、SR、SL/RR）、アルゴリズム/FB、パン、キーオンを対応付け
  - F ナンバー/ブロックをキーコード/キーフラクション（1/64 半音）に計算し直し（YM2612 のクロックから音程を合わせます）
  - LFO の周波数・PMS/AMS を近い値に変換
- YM2612 の DAC：データブロック（0x67）、0x8n、0xE0、DAC ストリーム（0x90〜0x95）に対応。出力 1 サンプルの間の値を平均して出すので、高いレートの DAC もつぶれません
- SegaPCM：16 チャンネル、ROM データブロック（0x67 type 0x80）、メモリ書き込み（0xC0）、バンク切り替え（ヘッダ 0x3C）に対応。チップの 31.25 kHz のうち 1 サンプルおきに読み、15.625 kHz で出します。M3 が重い曲では `SPCM_DIV` を 2 にすると 7.8 kHz 計算＋直線補間になり、負荷が約半分になります（音程とループ位置はほぼ正確）。OKIM6258 のブロック表と RAM を共用しているので、両方を使う曲では SegaPCM が優先です
- OKIM6258：0xB7 の書き込み、データブロック（0x67 type 0x04）、DAC ストリームに対応。クロック（4/8 MHz）と分周（1/512・768・1024）の切り替え、パンにも対応
- YM2151 の曲のクロックが 4 MHz 以外（3.579545 MHz など）なら、キーコードをずらして音程を合わせます
- .vgz（gzip 圧縮）もそのまま再生できます。M3 が読み込みながら展開します（`fw/src/inflate.c`、32 KB の辞書は HyperRAM 上を参照）。曲名（GD3）はファイルの末尾にあるので、展開が終わってから表示されます
- 曲は microSD から HyperRAM（8 MB）へ読み込みながら再生。読み込みが追いつかないときは、曲の時間を止めて待ちます
- ループは 2 回、その後 5 秒でフェードアウト（キャリアの TL と PSG の音量を下げる）
- GD3 タグの曲名を 16 ドットの漢字フォントで表示（`FONT16.FNT` と `UNI2SJIS.TBL` があるとき）
- レベルメーター：FM 1〜8 | PCM | PSG 1〜3、ノイズ

## 制限

- YM2612 の変換で再現しないもの：SSG-EG、ch3 の効果音モード（オペレータごとの周波数）、タイマー / CSM。
  YM2151 は 62.5 kHz、YM2612 は 53.3 kHz で動くため、エンベロープが約 17 % 速くなります。音色は「近い音」です
- YM2608 のリズム音源は鳴りません（UART のログに `(+ chips not emulated)` と出ます）。
  SSG は SN76489 で近い音にしています。SN76489 より低い音（約 109 Hz 未満）は 1 オクターブ上げ、ハードウェア・エンベロープは一定の音量（`SSG_ENV_LEVEL`、`fw/src/fm.c`）、ノイズは SN76489 の 3 段階のうち近い周期になります
- YM2151 / YM2612 / YM2608 / YM2203 / SN76489 / OKIM6258 / SegaPCM 以外のチップ（YM2413、OKIM6295、RF5C68 など）のコマンドは読み飛ばします。UART のログに `(+ chips not emulated)` と出ます
- 2 チップ構成（デュアル YM2151 など）の 2 つ目は鳴りません

## ビルド

### FPGA

1. Gowin EDA（V1.9.12.03 で確認）を用意します。
2. EMPU（Cortex-M3）の IP は再配布できないため含めていません。[fpga/empu/README.md](fpga/empu/README.md) の手順で生成してください（MDX プレーヤーと同じ設定です）。
3. `fpga/` ディレクトリで `gw_sh build.tcl` を実行すると `fpga/impl/pnr/tangnano4k_vgm.fs` ができます。
   リソース：FF 81 %、CLS 92 %、BSRAM 10/10、DSP 1/8（タイミング達成）。

### ファームウェア（Cortex-M3）

Keil MDK（MDK-Lite 5.37 / Arm Compiler 6.18 で確認）で `fw/keil/vgm_player.uvprojx` をビルドすると、`fw/keil/Objects/vgm_player.bin` ができます。
コマンドラインでは `UV4.exe -b fw/keil/vgm_player.uvprojx` です（全体はサイズ優先 -Oz、音を作る vgm.c・snd.c・hram.c だけ -Os。内蔵 flash からの命令読み出しが遅い（約 3 倍）ため、再生の中心部分約 1.1 KB は SRAM にコピーして実行（`.ramfunc`、`keil/gw1nsr4c.sct`）。flash 約 31.7 KB / 32 KB、SRAM はほぼ満杯）。

### 書き込み

MDX プレーヤーと同じく、Gowin Programmer の MCU モード（CLI では `--run 29`）で `.fs` と `.bin` を書き込みます。

## microSD

```
/                  ← ここに *.VGM を置いても可
/FONT16.FNT        ← 曲名の漢字表示用（sd/FONT16.FNT をコピー）
/UNI2SJIS.TBL      ← GD3 の日本語曲名用（sd/UNI2SJIS.TBL をコピー）
/Sonic/            ← フォルダごとに VGM を置く
    *.VGM / *.VGZ
```

## 起動時の確認（UART 115200 bps、ピン 47）

起動すると PSG で「ピポ」（2 kHz → 1 kHz、0.2 秒ずつ）と鳴ります。FIFO → SN76489 → ミキサ → I2S の経路の確認です。
曲を始めると、UART に VGM のバージョン、YM2151 / YM2612 / YM2608 / SN76489 などのクロック、曲名、長さが出ます。

## 調整する値

実機で聞いて決める値です。

| 値 | 場所 | 初期値 | 意味 |
|---|---|---|---|
| `ATTEN` | `fw/src/main.c` | 1 | 出力全体の減衰（>> n） |
| `PSG_GAIN` | `fw/src/main.c` | 16 | SN76489 の音量（16 = 1.0） |
| `SSG_GAIN` | `fw/src/main.c` | 24 | YM2203 / YM2608 の曲の SSG の音量（SN76489 で鳴らす、16 = 1.0、最大 31） |
| `DAC_GAIN` | `fw/src/vgm.c` | 64 | YM2612 DAC の音量（(d − 128) × 64） |
| `SPCM_GAIN` | `fw/src/vgm.c` | 64 | SegaPCM の音量（16 で 1 チャンネル最大 ≒ FM 1 チャンネル） |
| `OKI_GAIN` | `fw/src/vgm.c` | 16 | X68000 ADPCM と YM2608 ADPCM の音量（12 bit × 16 = 16 bit フルスケール） |

## レジスタ

FPGA のレジスタは `fpga/rtl/opm_bus.v` の先頭に書いてあります。

## ライセンス

GNU General Public License v3.0（[LICENSE](LICENSE)）。

同梱している第三者のソースは、それぞれのライセンスに従います。

- `fpga/rtl/ikaopm/`：[IKAOPM](https://github.com/ika-musume/IKAOPM)（BSD 2-Clause、Raki）。Gowin 向けの小さな変更を加えています（`LOCAL_PATCHES.txt`）
- `fpga/rtl/jt89/`：[JT89](https://github.com/jotego/jt89)（GPL v3、Jose Tejada）
- `fw/fatfs/`：[FatFs](http://elm-chan.org/fsw/ff/)（ChaN、`fw/fatfs/LICENSE.txt`）
- `sd/FONT16.FNT`：東雲ゴシック 16 ドット太字（パブリックドメイン）を変換したもの
- `sd/UNI2SJIS.TBL`：`tools/gen_uni2sjis.js` で生成（Node の Shift_JIS デコーダから作成）
- `ym2612_jt12/`：jt12 を使った前の版（[JT12](https://github.com/jotego/jt12)、GPL v3）

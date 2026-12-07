# Pico 2 W Bluetooth キーボードブリッジ

Raspberry Pi Pico 2 W を USB キーボードとしてホスト（PC などのマシン）に挿し、
Bluetooth キーボードの入力をそのまま中継するファームウェアです。

- Bluetooth Classic と BLE の **両方** のキーボードに対応（機種を気にしなくてよい）
- 一度ペアリングしたキーボードを覚え、次からは電源を入れるだけで自動で再接続
- キーコードを変換せずにそのまま送るので、JIS 配列の ¥・ろ・変換・無変換なども落ちない
- USB 側はブートプロトコル対応のキーボード単体（通常版は USB シリアルなし）

> このプロジェクトは、Adafruit Learn のガイド
> [Pico Bluetooth Keyboard Bridge](https://learn.adafruit.com/pico-bluetooth-keyboard-bridge)
> を大いに参考にして作りました。

## 使い方

### LED の意味

| LED | 状態 | すること |
|---|---|---|
| 速い点滅 | 新しいキーボードを探している | キーボードをペアリングモードにする |
| ゆっくり点滅 | 覚えているキーボードを待っている | キーボードのキーを押して起こす |
| 点灯 | 接続中 | そのまま使える |

### 初めてつなぐ

1. Pico 2 W をホスト（PC など）の USB に挿す。LED が速く点滅する
2. キーボードをペアリングモードにする（多くの機種はペアリングボタンや Fn キーとの組み合わせ）
3. ブリッジが Classic と BLE を交互に探し、最初に見つけたキーボードとペアリングする
4. LED が点灯したら完了。キーボードは Pico に記憶される

ペアリングモードにしていないキーボードは見つかりません。近くにある他のキーボードを拾うことはありません。

> **セキュリティの注意**: 通常版は数字（パスキー）を使わない方式（Just Works）でペアリングするため、
> ペアリングの瞬間に第三者の機器が間に割り込む攻撃（中間者攻撃）を防げません。
> このブリッジはパスワードを含むキー入力をそのまま中継するので、ペアリングは周りに見知らぬ機器がない場所で行ってください。
> 一度ペアリングが済めば、以降の通信は暗号化されます。
> より安全にしたいときは、[デバッグ版でパスキーを打ってペアリング](#ペアリングがうまくいかないとき) してから通常版を書き込んでください
> （ペアリング情報は書き換えても残ります）。

### 2 回目から

電源を入れると LED がゆっくり点滅し、覚えているキーボードだけを待ちます。
キーボードのキーを押すと再接続して、LED が点灯します。

### 別のキーボードに替える

**BOOTSEL ボタンを 3 秒長押し** すると記憶が消え、LED が速い点滅（ペアリング待ち）に戻ります。

> キーボード側で別の機器とペアリングし直した場合も、この操作でペアリングをやり直してください。

## ペアリングがうまくいかないとき

ブリッジには画面がないので、通常版のファームは **数字（パスキー）を使わない方式** でペアリングします。
キーボードによっては「画面に出た数字を打ってください」という方式しか受け付けず、LED が速い点滅のまま進まないことがあります。
その場合は、PC でデバッグ版を使ってペアリングします。

1. デバッグ版を書き込み、PC につないでログを開く

   ```sh
   pio run -e debug -t upload
   pio device monitor -e debug
   ```

2. キーボードをペアリングモードにする
3. ログに `*** PASSKEY: 123456 ***` のように数字が出たら、**キーボードでその数字を打って Enter**
4. `connected to ... - ready` と出たらペアリング完了
5. 通常版を書き込む（ペアリング情報はフラッシュの別の場所にあるので、書き換えても残る）

   ```sh
   pio run -e release -t upload
   ```

古い方式（Bluetooth 2.0 以前）のキーボードは、ペアリング中に **`0000` と打って Enter** を押すとつながります（通常版・デバッグ版どちらでも）。

## ビルドと書き込み

[PlatformIO Core](https://docs.platformio.org/en/latest/core/) が必要です。

```sh
pio run -e release           # 通常版（USB キーボード単体）
pio run -e debug             # デバッグ版（USB キーボード + シリアルログ + パスキー表示）
pio test -e native           # PC 上でロジックのテスト
```

書き込み:

- 初回、または通常版を書き込んだ後は、**BOOTSEL を押しながら USB を挿して** から `pio run -e <env> -t upload`
  （通常版には USB シリアルがないので、自動でブートローダーに入れません）
- `.pio/build/<env>/firmware.uf2` を、BOOTSEL を押しながら挿したときに出てくるドライブへコピーしても書き込めます
- デバッグ版を書き込んである間は、`-t upload` だけで書き換えられます

| 環境 | USB の構成 | ペアリング方式 | ログ |
|---|---|---|---|
| `release` | キーボードのみ | 数字なし（Just Works） | なし |
| `debug` | キーボード + シリアル | パスキーをログに表示 | あり（115200bps） |

## 構成

```
src/
  main.cpp          setup / loop、USB への送信、LED、BOOTSEL 長押し
  bt_host.cpp       Bluetooth HID ホスト（BTstack を直接使用。Classic と BLE の両対応）
  usb_keyboard.cpp  USB HID ブートキーボード（Adafruit TinyUSB）
  debug_log.cpp     デバッグ版のログ（割り込みから安全に書けるリングバッファ）
lib/bridge_core/    ハードウェアに依存しないロジック（PC でテストできる）
  key_report        HID の入力を 8 バイトのブートキーボードレポートに組み立てる
  report_queue      Bluetooth → USB のレポートの受け渡し（溢れても最後の状態は必ず届く）
  device_filter     見つけた機器がペアリングモードのキーボードかの判定
test/test_bridge_core/  bridge_core のテスト（Unity）
```

### 仕組み

- **USB 側**: Adafruit TinyUSB で、ブートプロトコルのキーボードとして 8 バイトのレポートを直接送ります。
  通常版では、TinyUSB が既定で追加する USB シリアルを外し、キーボード単体のデバイスにしています。
- **Bluetooth 側**: arduino-pico 付属の `BluetoothHIDMaster` は Classic と BLE のどちらか一方しか扱えないため、
  BTstack を直接使っています（`hid_host` で Classic、`hids_client` で BLE）。
  - ペアリング待ち: Classic の問い合わせ（約 5 秒）と BLE のアクティブスキャン（5 秒）を交互に行います
  - Classic は Class of Device が「キーボード」の機器、BLE は Discoverable フラグが立ち、
    Appearance がキーボード、または HID サービスを広告している機器だけを相手にします
  - 入力レポートは HID ディスクリプターに従って解析するので、レポートプロトコルのキーボード
    （レポート ID 付き、NKRO など）にも対応します
- **ペアリング情報**: Classic のリンクキー、BLE の鍵、「どのキーボードを覚えているか」の記録は、
  すべて BTstack の TLV（フラッシュ上の専用領域）に保存されます。
- **割り込みとの受け渡し**: BTstack のコールバックは割り込みの中で呼ばれるため、そこでは USB に送らず、
  キューに積むだけにしています。`loop()` が割り込みを止めて取り出し、USB に送ります。

## 制限・未確認のこと

- アドレスを定期的に変える BLE キーボード（Resolvable Private Address を使う機種）は、
  ペアリングはできても再接続できない可能性があります
- 音量などのメディアキー（Consumer Control）は中継しません
- ホスト側の Caps Lock などの LED 状態は、キーボードへ返していません
- 同時に押せるキーは修飾キー以外で 6 個まで（ブートキーボードの仕様）。7 個以上押している間は、ホストが新しい入力を無視します

## 参考

- [Pico Bluetooth Keyboard Bridge（Adafruit Learn）](https://learn.adafruit.com/pico-bluetooth-keyboard-bridge) — このプロジェクトの土台として大いに参考にしたガイド
- [Bluetooth HID Master（arduino-pico）](https://arduino-pico.readthedocs.io/en/latest/hidmaster.html)
- [USB（arduino-pico）](https://arduino-pico.readthedocs.io/en/latest/usb.html)
- BTstack の `example/hid_host_demo.c`、`example/hog_host_demo.c`
- [Adafruit_TinyUSB_Arduino issue #400](https://github.com/adafruit/Adafruit_TinyUSB_Arduino/issues/400)

## ライセンス

[MIT License](LICENSE)

ビルド時に取り込むライブラリ（arduino-pico、Adafruit TinyUSB、BTstack など）は、それぞれのライセンスに従います。
BTstack は、Raspberry Pi が Pico 2 W 向けに許諾しているライセンス（pico-sdk の `LICENSE.RP`）のもとで使っています。

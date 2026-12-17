package com.osuvkb.client

import android.content.Context
import android.util.Log
import java.io.File
import java.util.concurrent.TimeUnit

data class RootHidResult(
    val ok: Boolean,
    val devPath: String = "",
    val udcStatePath: String = "",
    val message: String = ""
)

object RootHidManager {

    private val HID_USAGE_MAP = mapOf(
        "A" to 0x04, "B" to 0x05, "C" to 0x06, "D" to 0x07,
        "E" to 0x08, "F" to 0x09, "G" to 0x0A, "H" to 0x0B,
        "I" to 0x0C, "J" to 0x0D, "K" to 0x0E, "L" to 0x0F,
        "M" to 0x10, "N" to 0x11, "O" to 0x12, "P" to 0x13,
        "Q" to 0x14, "R" to 0x15, "S" to 0x16, "T" to 0x17,
        "U" to 0x18, "V" to 0x19, "W" to 0x1A, "X" to 0x1B,
        "Y" to 0x1C, "Z" to 0x1D,
        "1" to 0x1E, "2" to 0x1F, "3" to 0x20, "4" to 0x21,
        "5" to 0x22, "6" to 0x23, "7" to 0x24, "8" to 0x25,
        "9" to 0x26, "0" to 0x27,
        "ENTER" to 0x28, "ESC" to 0x29, "SPACE" to 0x2C,
        "RIGHT" to 0x4F, "LEFT" to 0x50, "DOWN" to 0x51, "UP" to 0x52
    )

    fun parseHidUsage(name: String, fallback: Int): Int {
        val norm = name.trim().uppercase().removePrefix("KEY_")
        HID_USAGE_MAP[norm]?.let { return it }
        val parsed = if (norm.startsWith("0X")) {
            norm.removePrefix("0X").toIntOrNull(16)
        } else {
            norm.toIntOrNull()
        }
        return if (parsed != null && parsed in 1..255) parsed else fallback
    }

    fun helperBinaryPath(context: Context): String {
        val candidate = File(context.applicationInfo.nativeLibraryDir, "libosuvkb_hid_helper.so")
        return if (candidate.exists()) candidate.absolutePath else ""
    }

    /**
     * Ensures a ConfigFS USB HID Boot Keyboard gadget function is bound and returns its /dev/hidgX
     * and /sys/class/udc/<udc>/state paths. Aborts safely if the USB cable is not attached/configured.
     */
    fun setupGadget(): RootHidResult {
        // Standard 63-byte USB HID Boot Keyboard report descriptor
        val descHex = "\\x05\\x01\\x09\\x06\\xa1\\x01\\x05\\x07\\x19\\xe0\\x29\\xe7" +
            "\\x15\\x00\\x25\\x01\\x75\\x01\\x95\\x08\\x81\\x02\\x95\\x01\\x75\\x08\\x81\\x03" +
            "\\x95\\x05\\x75\\x01\\x05\\x08\\x19\\x01\\x29\\x05\\x91\\x02\\x95\\x01\\x75\\x03" +
            "\\x91\\x03\\x95\\x06\\x75\\x08\\x15\\x00\\x25\\x65\\x05\\x07\\x19\\x00\\x29\\x65" +
            "\\x81\\x00\\xc0"

        val script = """
            set -e
            G=""
            for d in /config/usb_gadget/g1 /config/usb_gadget/*; do
              if [ -d "${'$'}d" ] && [ -e "${'$'}d/UDC" ]; then
                G="${'$'}d"
                break
              fi
            done
            if [ -z "${'$'}G" ]; then
              echo "ERR:NO_GADGET"
              exit 2
            fi

            CUR_CFG=$(getprop sys.usb.config 2>/dev/null || true)
            CUR_PID=$(cat "${'$'}G/idProduct" 2>/dev/null || true)
            HAS_ACC_LINK=0
            for lk in "${'$'}G/configs/"*/*; do
              if [ -L "${'$'}lk" ]; then
                case "$(readlink "${'$'}lk" 2>/dev/null || true)" in
                  *accessory*) HAS_ACC_LINK=1 ;;
                esac
              fi
            done
            NEED_REBIND=0
            case "${'$'}CUR_CFG:${'$'}CUR_PID:${'$'}HAS_ACC_LINK" in
              *accessory*|*2d00*|*2d01*|:1|*:1)
                setprop sys.usb.config none || true
                sleep 0.25
                setprop sys.usb.config adb || true
                k=0
                while [ ${'$'}k -lt 25 ]; do
                  ST_PID=$(cat "${'$'}G/idProduct" 2>/dev/null || true)
                  ST_ACC=0
                  for lk in "${'$'}G/configs/"*/*; do
                    if [ -L "${'$'}lk" ]; then
                      case "$(readlink "${'$'}lk" 2>/dev/null || true)" in
                        *accessory*) ST_ACC=1 ;;
                      esac
                    fi
                  done
                  if [ "${'$'}ST_ACC" -eq 0 ] && [ "${'$'}ST_PID" != "0x2d00" ] && [ "${'$'}ST_PID" != "0x2d01" ]; then
                    break
                  fi
                  sleep 0.1
                  k=$((k + 1))
                done
                sleep 0.2
                NEED_REBIND=1
                ;;
            esac

            ORIG_UDC=$(cat "${'$'}G/UDC" 2>/dev/null || true)
            UDC_VAL="${'$'}ORIG_UDC"
            if [ -z "${'$'}UDC_VAL" ]; then
              UDC_VAL=$(ls /sys/class/udc 2>/dev/null | head -n 1 || true)
              NEED_REBIND=1
            fi
            if [ -z "${'$'}UDC_VAL" ]; then
              echo "ERR:NO_USB_CABLE"
              exit 6
            fi
            UDC_STATE_PATH="/sys/class/udc/${'$'}UDC_VAL/state"
            if [ -r "${'$'}UDC_STATE_PATH" ]; then
              UDC_STATE=$(cat "${'$'}UDC_STATE_PATH" 2>/dev/null || true)
              if [ "${'$'}UDC_STATE" = "not attached" ]; then
                echo "ERR:NO_USB_CABLE"
                exit 6
              fi
            else
              UDC_STATE_PATH=""
            fi

            C=""
            for c in "${'$'}G/configs/b.1" "${'$'}G/configs/"*; do
              if [ -d "${'$'}c" ]; then
                C="${'$'}c"
                break
              fi
            done
            if [ -z "${'$'}C" ]; then
              echo "ERR:NO_CONFIG"
              exit 3
            fi

            F="${'$'}G/functions/hid.osu_vkb"
            if [ ! -d "${'$'}F" ]; then
              mkdir -p "${'$'}F" || { echo "ERR:NO_HID_FUNCTION"; exit 4; }
              echo 1 > "${'$'}F/protocol"
              echo 1 > "${'$'}F/subclass"
              echo 8 > "${'$'}F/report_length"
              printf '$descHex' > "${'$'}F/report_desc"
              NEED_REBIND=1
            fi

            KEPT_LINK=""
            for lk in "${'$'}C"/*; do
              if [ -L "${'$'}lk" ]; then
                DEST=$(readlink "${'$'}lk" 2>/dev/null || true)
                case "${'$'}DEST" in
                  *hid.osu_vkb)
                    BASE_NAME=$(basename "${'$'}lk")
                    if [ "${'$'}BASE_NAME" = "z_hid_osu_vkb" ] && [ -z "${'$'}KEPT_LINK" ]; then
                      KEPT_LINK="${'$'}lk"
                    else
                      rm -f "${'$'}lk"
                      NEED_REBIND=1
                    fi
                    ;;
                esac
              fi
            done

            if [ -z "${'$'}KEPT_LINK" ]; then
              LINK_PATH="${'$'}C/z_hid_osu_vkb"
              ln -s "${'$'}F" "${'$'}LINK_PATH"
              NEED_REBIND=1
            fi

            DEV_NUM=""
            if [ -r "${'$'}F/dev" ]; then
              DEV_NUM=$(cat "${'$'}F/dev" 2>/dev/null || true)
            fi
            if [ "${'$'}NEED_REBIND" -eq 1 ] || [ -z "${'$'}DEV_NUM" ]; then
              if [ -n "${'$'}ORIG_UDC" ]; then
                echo "" > "${'$'}G/UDC"
                sleep 0.2
              fi
              echo "${'$'}UDC_VAL" > "${'$'}G/UDC"
              i=0
              while [ ${'$'}i -lt 20 ]; do
                if [ -z "${'$'}UDC_STATE_PATH" ]; then
                  break
                fi
                ST=$(cat "${'$'}UDC_STATE_PATH" 2>/dev/null || true)
                if [ "${'$'}ST" = "configured" ] || [ "${'$'}ST" = "suspended" ]; then
                  break
                fi
                sleep 0.1
                i=$((i + 1))
              done
              if [ -r "${'$'}F/dev" ]; then
                DEV_NUM=$(cat "${'$'}F/dev" 2>/dev/null || true)
              fi
            fi

            if [ -n "${'$'}UDC_STATE_PATH" ]; then
              ST=$(cat "${'$'}UDC_STATE_PATH" 2>/dev/null || true)
              if [ "${'$'}ST" = "not attached" ]; then
                echo "ERR:NO_USB_CABLE"
                exit 6
              fi
            fi

            TARGET=""
            if [ -n "${'$'}DEV_NUM" ]; then
              MAJ=${'$'}{DEV_NUM%:*}
              MIN=${'$'}{DEV_NUM#*:}
              for p in /dev/hidg*; do
                if [ -c "${'$'}p" ]; then
                  PM=$(stat -c '%t:%T' "${'$'}p" 2>/dev/null || true)
                  if [ -n "${'$'}PM" ]; then
                    PMAJ=$(printf "%d" "0x${'$'}{PM%:*}" 2>/dev/null || echo "")
                    PMIN=$(printf "%d" "0x${'$'}{PM#*:}" 2>/dev/null || echo "")
                    if [ "${'$'}PMAJ:${'$'}PMIN" = "${'$'}MAJ:${'$'}MIN" ]; then
                      TARGET="${'$'}p"
                      break
                    fi
                  fi
                fi
              done
            fi
            if [ -z "${'$'}TARGET" ]; then
              i=0
              while [ ${'$'}i -lt 10 ]; do
                if [ -c /dev/hidg0 ]; then
                  TARGET="/dev/hidg0"
                  break
                fi
                sleep 0.1
                i=$((i + 1))
              done
            fi
            if [ -z "${'$'}TARGET" ]; then
              echo "ERR:NO_HIDG_DEV"
              exit 5
            fi
            chmod 0666 "${'$'}TARGET" 2>/dev/null || true
            echo "OK:${'$'}TARGET|${'$'}UDC_STATE_PATH"
        """.trimIndent()

        return try {
            val proc = ProcessBuilder("su", "-c", script)
                .redirectErrorStream(true)
                .start()
            val finished = proc.waitFor(30, TimeUnit.SECONDS)
            if (!finished) {
                proc.destroyForcibly()
                return RootHidResult(false, message = "Root 授权超时")
            }
            val output = proc.inputStream.bufferedReader().readText().trim()
            Log.i("OsuVkbHid", "setupGadget exit=${proc.exitValue()} out=$output")
            val okLine = output.lineSequence().lastOrNull { it.startsWith("OK:") }
            if (proc.exitValue() == 0 && okLine != null) {
                val payload = okLine.removePrefix("OK:")
                val parts = payload.split("|", limit = 2)
                RootHidResult(
                    ok = true,
                    devPath = parts[0].trim(),
                    udcStatePath = parts.getOrNull(1)?.trim().orEmpty()
                )
            } else {
                val errLine = output.lineSequence().lastOrNull { it.startsWith("ERR:") } ?: output
                val friendly = when (errLine) {
                    "ERR:NO_USB_CABLE", "ERR:USB_NOT_CONFIGURED" -> "请先连接 USB 数据线"
                    else -> errLine.ifBlank { "Root/HID 初始化失败 (${proc.exitValue()})" }
                }
                RootHidResult(false, message = friendly)
            }
        } catch (t: Throwable) {
            RootHidResult(false, message = t.message ?: "无法调用 su")
        }
    }

    /**
     * Removes any hid.osu_vkb symlink from ConfigFS active config and rebinds UDC cleanly
     * when switching away from Root HID mode.
     */
    fun teardownGadget() {
        val script = """
            G=""
            for d in /config/usb_gadget/g1 /config/usb_gadget/*; do
              if [ -d "${'$'}d" ] && [ -e "${'$'}d/UDC" ]; then
                G="${'$'}d"
                break
              fi
            done
            [ -n "${'$'}G" ] || exit 0
            C=""
            for c in "${'$'}G/configs/b.1" "${'$'}G/configs/"*; do
              if [ -d "${'$'}c" ]; then
                C="${'$'}c"
                break
              fi
            done
            [ -n "${'$'}C" ] || exit 0
            REMOVED=0
            for lk in "${'$'}C"/*; do
              if [ -L "${'$'}lk" ]; then
                DEST=$(readlink "${'$'}lk" 2>/dev/null || true)
                case "${'$'}DEST" in
                  *hid.osu_vkb)
                    rm -f "${'$'}lk"
                    REMOVED=1
                    ;;
                esac
              fi
            done
            if [ "${'$'}REMOVED" -eq 1 ]; then
              UDC_VAL=$(cat "${'$'}G/UDC" 2>/dev/null || true)
              if [ -n "${'$'}UDC_VAL" ]; then
                echo "" > "${'$'}G/UDC"
                sleep 0.15
                echo "${'$'}UDC_VAL" > "${'$'}G/UDC"
              fi
            fi
        """.trimIndent()
        try {
            val proc = ProcessBuilder("su", "-c", script)
                .redirectErrorStream(true)
                .start()
            proc.waitFor(10, TimeUnit.SECONDS)
        } catch (_: Throwable) {
        }
    }
}

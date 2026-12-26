package com.ledctl.app

import android.Manifest
import android.annotation.SuppressLint
import android.app.Activity
import android.app.AlertDialog
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.bluetooth.le.BluetoothLeScanner
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.content.pm.PackageManager
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.ParcelUuid
import android.webkit.JavascriptInterface
import android.webkit.WebView
import android.webkit.WebViewClient
import org.json.JSONObject
import java.util.UUID

private val SVC = UUID.fromString("6e400001-b5a3-f393-e0a9-e50e24dcca9e")
private val RX = UUID.fromString("6e400002-b5a3-f393-e0a9-e50e24dcca9e")
private val TX = UUID.fromString("6e400003-b5a3-f393-e0a9-e50e24dcca9e")
private val CCCD = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")

/** Dieu khien den ESP32-C3 qua BLE. Quyen duoc kiem tra trong connect() truoc moi lenh Bluetooth. */
@SuppressLint("MissingPermission")
@Suppress("DEPRECATION")
class BleActivity : Activity() {

    private lateinit var web: WebView
    private val ui = Handler(Looper.getMainLooper())
    private var gatt: BluetoothGatt? = null
    private var rx: BluetoothGattCharacteristic? = null
    private var scanner: BluetoothLeScanner? = null
    private val found = LinkedHashMap<String, BluetoothDevice>()
    private val queue = ArrayDeque<String>()
    private var writing = false
    private var scanning = false
    private var pageReady = false
    private var asked = false

    inner class Bridge {
        @JavascriptInterface
        fun connect() {
            ui.post { asked = false; this@BleActivity.connect() }
        }

        @JavascriptInterface
        fun send(text: String) {
            ui.post {
                if (rx != null && queue.size < 50) queue.addLast(text)
                pump()
            }
        }
    }

    @SuppressLint("SetJavaScriptEnabled")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        web = WebView(this)
        web.setBackgroundColor(Color.parseColor("#111827"))
        web.settings.javaScriptEnabled = true
        web.addJavascriptInterface(Bridge(), "AndroidBle")
        web.webViewClient = object : WebViewClient() {
            override fun onPageFinished(view: WebView, url: String) {
                pageReady = true
                this@BleActivity.connect()
            }
        }
        setContentView(web)
        web.loadUrl("file:///android_asset/ble.html")
    }

    override fun onStart() {
        super.onStart()
        if (pageReady) connect()
    }

    override fun onStop() {
        stopScan()
        close()
        super.onStop()
    }

    override fun onDestroy() {
        ui.removeCallbacksAndMessages(null)
        web.destroy()
        super.onDestroy()
    }

    private fun state(ok: Boolean, msg: String) {
        if (!isDestroyed) web.evaluateJavascript("window.bleState&&window.bleState($ok,${JSONObject.quote(msg)})", null)
    }

    private fun needed(): Array<String> =
        if (Build.VERSION.SDK_INT >= 31) arrayOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
        else arrayOf(Manifest.permission.ACCESS_FINE_LOCATION)

    override fun onRequestPermissionsResult(code: Int, permissions: Array<out String>, results: IntArray) {
        if (results.isNotEmpty() && results.all { it == PackageManager.PERMISSION_GRANTED }) connect()
        else state(false, "Chưa được cấp quyền Bluetooth, bấm để thử lại")
    }

    private fun connect() {
        if (scanning || gatt != null) return
        if (needed().any { checkSelfPermission(it) != PackageManager.PERMISSION_GRANTED }) {
            if (!asked) {
                asked = true
                requestPermissions(needed(), 1)
            }
            return
        }
        val adapter = (getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager).adapter
        val s = if (adapter != null && adapter.isEnabled) adapter.bluetoothLeScanner else null
        if (s == null) {
            state(false, "Hãy bật Bluetooth rồi bấm lại")
            return
        }
        scanner = s
        found.clear()
        scanning = true
        state(false, "Đang tìm đèn…")
        val filter = ScanFilter.Builder().setServiceUuid(ParcelUuid(SVC)).build()
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        s.startScan(listOf(filter), settings, scanCb)
        ui.postDelayed(scanDone, 6000)
    }

    private val scanCb = object : ScanCallback() {
        override fun onScanResult(type: Int, result: ScanResult) {
            ui.post {
                if (!scanning) return@post
                val d = result.device
                found[d.address] = d
                if (d.address == getPreferences(Context.MODE_PRIVATE).getString("mac", null)) {
                    stopScan()
                    open(d)
                }
            }
        }
    }

    private val scanDone = Runnable {
        stopScan()
        val list = found.values.toList()
        when (list.size) {
            0 -> state(false, "Không thấy đèn (Android 11 trở xuống cần bật Vị trí). Bấm để thử lại")
            1 -> open(list[0])
            else -> AlertDialog.Builder(this)
                .setTitle("Chọn đèn để ghép nối")
                .setItems(list.map { "${it.name ?: "ESP32"}  ${it.address}" }.toTypedArray()) { _, i -> open(list[i]) }
                .show()
        }
    }

    private fun stopScan() {
        if (!scanning) return
        scanning = false
        ui.removeCallbacks(scanDone)
        try {
            scanner?.stopScan(scanCb)
        } catch (_: Exception) {
        }
    }

    private fun open(d: BluetoothDevice) {
        close()
        state(false, "Đang kết nối…")
        gatt = d.connectGatt(this, false, gattCb, BluetoothDevice.TRANSPORT_LE)
    }

    private fun close() {
        gatt?.disconnect()
        gatt?.close()
        gatt = null
        rx = null
        queue.clear()
        writing = false
    }

    private fun fail(msg: String) {
        close()
        state(false, msg)
    }

    private fun pump() {
        val g = gatt ?: return
        val c = rx ?: return
        if (writing || queue.isEmpty()) return
        c.value = queue.removeFirst().toByteArray()
        writing = g.writeCharacteristic(c)
    }

    private val gattCb = object : BluetoothGattCallback() {
        private fun onUi(g: BluetoothGatt, block: () -> Unit) {
            ui.post { if (g === gatt) block() }   // bo qua callback cua ket noi cu
        }

        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) = onUi(g) {
            if (status == BluetoothGatt.GATT_SUCCESS && newState == BluetoothProfile.STATE_CONNECTED) {
                if (!g.requestMtu(185)) g.discoverServices()
            } else fail("Mất kết nối, bấm để nối lại")
        }

        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) = onUi(g) {
            g.discoverServices()
        }

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) = onUi(g) {
            val svc = g.getService(SVC)
            val tx = svc?.getCharacteristic(TX)
            val d = tx?.getDescriptor(CCCD)
            if (svc == null || tx == null || d == null || svc.getCharacteristic(RX) == null) {
                fail("Thiết bị này không phải đèn ESP32")
            } else {
                g.setCharacteristicNotification(tx, true)
                d.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                if (!g.writeDescriptor(d)) fail("Không bật được nhận dữ liệu, bấm để thử lại")
            }
        }

        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) = onUi(g) {
            rx = g.getService(SVC)?.getCharacteristic(RX)
            getPreferences(Context.MODE_PRIVATE).edit().putString("mac", g.device.address).apply()
            state(true, "Đã kết nối ✓")
        }

        override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, status: Int) = onUi(g) {
            writing = false
            pump()
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic) {
            val text = String(c.value)
            onUi(g) { web.evaluateJavascript("window.bleData&&window.bleData(${JSONObject.quote(text)})", null) }
        }
    }
}

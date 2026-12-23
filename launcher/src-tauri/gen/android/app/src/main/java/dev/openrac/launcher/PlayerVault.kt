// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 the OpenRAC contributors

package dev.openrac.launcher

import android.content.Context
import android.provider.Settings
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import java.security.KeyStore
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

internal object PlayerVault {
  private const val ALIAS = "openrac.player.v1"

  private const val SESSION = "openrac.player.boot.v1"

  // Authenticate the system boot count and file fingerprint separately from the permanent vault.
  @Synchronized fun session(context: Context, action: String, slot: String, input: ByteArray): ByteArray {
    val prefs = context.getSharedPreferences(SESSION, Context.MODE_PRIVATE)
    fun clear() {
      prefs.edit().clear().commit()
      KeyStore.getInstance("AndroidKeyStore").apply { load(null) }.deleteEntry(SESSION)
    }
    if (action == "remove") {
      clear()
      return byteArrayOf()
    }
    val boot = Settings.Global.getInt(context.contentResolver, Settings.Global.BOOT_COUNT)
    val scope = "$boot/$slot".toByteArray()
    if (action == "store") {
      clear()
      val sealed = crypt(true, input, SESSION, scope)
      check(prefs.edit().putInt("boot", boot).putString("sealed", Base64.encodeToString(sealed, Base64.NO_WRAP)).commit())
      return byteArrayOf()
    }
    require(action == "load")
    if (prefs.getInt("boot", -1) != boot) {
      clear()
      return byteArrayOf()
    }
    val encoded = prefs.getString("sealed", null) ?: return byteArrayOf()
    require(encoded.length == 80)
    return crypt(false, Base64.decode(encoded, Base64.NO_WRAP), SESSION, scope)
  }

  @Synchronized fun crypt(seal: Boolean, bytes: ByteArray, alias: String = ALIAS, scope: ByteArray? = null): ByteArray {
    val store = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
    val key = store.getKey(alias, null) as? SecretKey ?: run {
      require(seal)
      val spec = KeyGenParameterSpec.Builder(alias, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
        .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
        .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
        .setKeySize(256)
        .build()
      KeyGenerator.getInstance("AES", "AndroidKeyStore").apply { init(spec) }.generateKey()
    }
    val cipher = Cipher.getInstance("AES/GCM/NoPadding")
    if (seal) {
      cipher.init(Cipher.ENCRYPT_MODE, key)
      if (scope != null) cipher.updateAAD(scope)
      return cipher.iv + cipher.doFinal(bytes)
    }
    cipher.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(128, bytes, 0, 12))
    if (scope != null) cipher.updateAAD(scope)
    return cipher.doFinal(bytes, 12, bytes.size - 12)
  }
}

package com.example

import android.app.PendingIntent
import android.content.Context
import android.content.Intent

fun kotlinBugs(ctx: Context, name: String?) {
    val len = name!!.length
    val pi = PendingIntent.getActivity(ctx, 0, Intent("com.test.ACT"), PendingIntent.FLAG_MUTABLE)
}

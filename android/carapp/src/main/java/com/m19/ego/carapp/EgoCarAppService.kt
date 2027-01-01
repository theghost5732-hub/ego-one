// An Android Auto experiment that is deliberately not wired into the build.
// Read README.md in this folder first: live car diagnostics is not a category
// the Car App Library supports, so this would not appear on a car's screen even
// if it were built, signed and reviewed.
package com.m19.ego.carapp

import android.content.Intent
import androidx.car.app.CarAppService
import androidx.car.app.Session
import androidx.car.app.validation.HostValidator

class EgoCarAppService : CarAppService() {
    override fun createHostValidator(): HostValidator =
        HostValidator.ALLOW_ALL_HOSTS_VALIDATOR // DHU only; never ship this.

    override fun onCreateSession(): Session = EgoSession()
}

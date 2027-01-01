// One screen, one line. It exists to show the shape of a Car App session, not to
// report anything real: the numbers would come from the bridge's /api/obd, and
// the bridge is what actually displays them today (see dashboard/web/obd.html).
package com.m19.ego.carapp

import android.content.Intent

import androidx.car.app.CarContext
import androidx.car.app.Screen
import androidx.car.app.Session
import androidx.car.app.model.CarText
import androidx.car.app.model.MessageTemplate
import androidx.car.app.model.Template

class EgoSession : Session() {
    override fun onCreateScreen(intent: Intent): Screen = EgoScreen(carContext)
}

class EgoScreen(carContext: CarContext) : Screen(carContext) {
    override fun onGetTemplate(): Template =
        MessageTemplate.Builder(CarText.create("EGO One: car data is on the dashboard, not here."))
            .setTitle(CarText.create("EGO One"))
            .build()
}

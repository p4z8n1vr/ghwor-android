package com.p4z8n1vr.ghwor

import org.libsdl.app.SDLActivity

class MainActivity : SDLActivity() {
    override fun getLibraries(): Array<String> = arrayOf("SDL3", "rexbase", "main")
}

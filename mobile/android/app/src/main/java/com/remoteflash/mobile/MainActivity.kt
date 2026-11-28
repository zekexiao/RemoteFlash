package com.remoteflash.mobile

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.BackHandler
import androidx.activity.compose.setContent
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContent {
            MaterialTheme(colorScheme = darkColorScheme()) {
                Surface(modifier = Modifier.fillMaxSize(), color = MaterialTheme.colorScheme.background) {
                    App()
                }
            }
        }
    }
}

private enum class Screen { Connect, Session }

private class ConnectParams(
    val target: String,
    val password: String,
    val relay: String,
    val forceRelay: Boolean,
)

@Composable
private fun App() {
    val scope = rememberCoroutineScope()
    val controller = remember { SessionController(scope) }
    var screen by remember { mutableStateOf(Screen.Connect) }
    var params by remember { mutableStateOf<ConnectParams?>(null) }

    when (screen) {
        Screen.Connect -> ConnectScreen(onConnect = { target, password, relay, forceRelay ->
            val isId = target.all { it.isDigit() } && target.length == 9
            val ok = controller.start(
                host = if (isId) "" else target,
                port = 47800,
                password = password,
                relay = relay,
                id = if (isId) target else "",
                forceRelay = forceRelay,
            )
            if (ok) {
                params = ConnectParams(target, password, relay, forceRelay)
                screen = Screen.Session
            }
            ok
        })
        Screen.Session -> {
            BackHandler {
                controller.stop()
                screen = Screen.Connect
            }
            SessionScreen(controller = controller, onDisconnect = {
                controller.stop()
                screen = Screen.Connect
            })
        }
    }
}

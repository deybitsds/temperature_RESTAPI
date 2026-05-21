# Introducción

El sistema implementado constituye una plataforma integral de monitoreo ambiental y control de actuadores que combina un subsistema de sensado de temperatura, humedad e índice de calor con un subsistema de semáforo LED controlado remotamente. El proyecto integra dos dominios físicos —lectura de variables ambientales y accionamiento de luces— en una misma infraestructura web, permitiendo que un microcontrolador ESP32 publique datos de un sensor DHT11 hacia un servidor Django y, simultáneamente, consulte el estado de un semáforo cuyos LEDs se encienden o apagan según la voluntad del operador a través de una interfaz web.

La motivación del sistema es doble: por un lado, registrar y visualizar en tiempo real las condiciones ambientales de un espacio físico; por el otro, demostrar la capacidad de actuación remota sobre dispositivos LED desde el mismo tablero de control, cerrando así un bucle sensor–servidor–actuador que constituye la esencia de una aplicación de Internet de las Cosas (IoT). El desarrollo se organiza en cuatro iteraciones de firmware Arduino que evolucionan desde la lectura aislada del sensor hasta la integración completa de ambas funcionalidades, junto con una aplicación Django compuesta por dos módulos independientes: `temperature` para el manejo de lecturas ambientales y `semaphoree` para el control del semáforo LED.

# Arquitectura

La arquitectura del sistema se divide en tres capas bien diferenciadas.

**Capa embebida.** Consiste en un microcontrolador ESP32 que ejecuta firmware escrito en Arduino C++. El firmware ha pasado por cuatro versiones progresivas: en la primera (`1.cont_temp.ino`) solo se lee el sensor DHT11 y se imprimen los valores por puerto serial; en la segunda (`2.cont_wifi.ino`) se agrega conectividad WiFi y la capacidad de enviar las lecturas mediante HTTP POST a un servidor remoto; en la tercera (`3.cont_semaphore.ino`) se abandona el sensor y se implementa exclusivamente la consulta del estado del semáforo mediante HTTP GET para encender o apagar tres LEDs; en la cuarta y definitiva (`4.final.ino`) se fusionan ambas rutinas en un solo ciclo que primero publica la lectura del DHT11 y luego consulta el estado del semáforo, ejecutándose ambas operaciones cada dos segundos.

**Capa de servidor.** Es una aplicación Django 5.2 con configuración ASGI que expone dos APIs REST bajo el prefijo común `/temperature/api/`. El módulo `temperature` recibe lecturas mediante `POST /temperature/api/store/`, las persiste en una base de datos SQLite y las retransmite en tiempo real a través de WebSockets hacia el dashboard de monitoreo. El módulo `semaphoree` expone `GET /temperature/api/semaphore/` para consultar el estado actual de los tres LEDs y `POST /temperature/api/semaphore/` para modificarlo. Ambas APIs carecen de autenticación (permisos abiertos con `AllowAny`) y están configuradas para aceptar peticiones de cualquier origen gracias a `CORS_ALLOW_ALL_ORIGINS = True`.

**Capa de presentación.** Se compone de dos interfaces web: un dashboard de monitoreo ambiental en `/temperature/api/show/` que muestra tarjetas con la última lectura, un gráfico de evolución temporal con Chart.js, una tabla de registros y una conexión WebSocket que actualiza los datos en vivo; y una interfaz de control del semáforo en `/temperature/api/semaphore/` que representa tres círculos luminosos simulados y cuatro botones (rojo, amarillo, verde y apagar) que disparan peticiones `POST` hacia la API.

El enrutamiento entre ambas capas se define en `config/urls.py` de la siguiente manera:

```python
urlpatterns = [
    path('admin/', admin.site.urls),
    path('temperature/', include('temperature.urls')),
    path('temperature/', include('semaphoree.urls')),
]
```

Y la configuración ASGI, que hace posible la comunicación WebSocket, se define en `config/asgi.py`:

```python
application = ProtocolTypeRouter({
    "http": django_asgi_app,
    "websocket": AuthMiddlewareStack(
        URLRouter(routing.websocket_urlpatterns)
    ),
})
```

La relación entre los componentes puede resumirse en el siguiente flujo de datos bidireccional:

<imagen> diagrama de bloques del sistema mostrando el ESP32 con DHT11 y tres LEDs, flechas HTTP hacia el servidor Django, y desde el navegador hacia el servidor, con las rutas /api/store/, /api/semaphore/ y /ws/temperature/ </imagen>

# Implementación

## Modelo de datos del semáforo

El modelo `SemaphoreState` en `semaphoree/models.py` es la representación más simple posible de un semáforo: tres campos booleanos (`red`, `yellow`, `green`) más un campo de marca temporal que se actualiza automáticamente en cada modificación.

```python
class SemaphoreState(models.Model):
    red = models.BooleanField(default=False)
    yellow = models.BooleanField(default=False)
    green = models.BooleanField(default=False)
    updated_at = models.DateTimeField(auto_now=True)

    class Meta:
        db_table = 'semaphore_state'
```

El diseño deliberadamente no impone restricciones de exclusividad mutua: es posible, por ejemplo, tener los tres LEDs encendidos simultáneamente. Esta decisión transfiere la lógica de estados válidos enteramente al cliente o a una futura capa de reglas de negocio.

El acceso a la instancia única del modelo se resuelve mediante la expresión `SemaphoreState.objects.get_or_create(pk=1)`, que garantiza que exista exactamente una fila en la tabla sin necesidad de configurar una tabla de un solo registro explícita en la migración. Este patrón singleton es intencional y práctico para un sistema con un único semáforo.

## API REST del semáforo

El `SemaphoreViewSet` en `semaphoree/views.py` expone dos acciones: `show` (GET) y `update` (POST). La acción `show` implementa negociación de contenido: si el cliente solicita `application/json` en el header `Accept` o envía `X-Requested-With: XMLHttpRequest`, devuelve JSON; en caso contrario, renderiza la plantilla HTML.

```python
class SemaphoreViewSet(viewsets.ViewSet):
    permission_classes = [AllowAny]

    def _get_state(self):
        state, _ = SemaphoreState.objects.get_or_create(pk=1)
        return state

    @action(detail=False, methods=['get'])
    def show(self, request):
        state = self._get_state()
        wants_json = (
            request.headers.get('Accept') == 'application/json'
            or request.headers.get('X-Requested-With') == 'XMLHttpRequest'
        )
        if wants_json:
            return Response({
                'red': state.red,
                'yellow': state.yellow,
                'green': state.green,
                'updated_at': state.updated_at.isoformat(),
            }, status=status.HTTP_200_OK)
        return render(request, 'semaphore_show.html', {'state': state})
```

La acción `update` recibe un payload JSON con los campos `red`, `yellow` y `green` (todos opcionales), actualiza solo los campos presentes conservando los valores previos para los ausentes, y persiste los cambios.

```python
    @action(detail=False, methods=['post'])
    def update(self, request):
        serializer = SemaphoreSerializer(data=request.data)
        if serializer.is_valid():
            state = self._get_state()
            state.red = serializer.validated_data.get('red', state.red)
            state.yellow = serializer.validated_data.get('yellow', state.yellow)
            state.green = serializer.validated_data.get('green', state.green)
            state.save()
            return Response({
                'status': 200,
                'msg': 'Estado guardado',
                'state': {
                    'red': state.red,
                    'yellow': state.yellow,
                    'green': state.green,
                }
            }, status=status.HTTP_200_OK)
        return Response(serializer.errors, status=status.HTTP_400_BAD_REQUEST)
```

El enrutamiento de esta API se define en `semaphoree/urls.py`:

```python
urlpatterns = [
    path('api/semaphore/', SemaphoreViewSet.as_view({'get': 'show', 'post': 'update'}), name='semaphore_show'),
]
```

## Serializador

El serializador en `semaphoree/serializer.py` declara tres campos booleanos opcionales. Al no existir un modelo asociado mediante `ModelSerializer`, se utiliza `Serializer` genérico con un método `validate` que retorna los atributos sin transformaciones adicionales.

```python
class SemaphoreSerializer(serializers.Serializer):
    red = serializers.BooleanField(required=False)
    yellow = serializers.BooleanField(required=False)
    green = serializers.BooleanField(required=False)

    def validate(self, attrs):
        return attrs
```

## Interfaz web de control del semáforo

La plantilla `semaphoree/templates/semaphore_show.html` presenta un diseño oscuro con tres círculos concéntricos que simulan las luces de un semáforo real. Cada círculo aplica una clase CSS condicional según el estado booleano correspondiente:

```html
<div class="semaphore">
    <div class="light {% if state.red %}on-red{% endif %}"></div>
    <div class="light {% if state.yellow %}on-yellow{% endif %}"></div>
    <div class="light {% if state.green %}on-green{% endif %}"></div>
</div>
```

Las clases `on-red`, `on-yellow` y `on-green` activan colores vivos con efectos de sombra y resplandor (`box-shadow`), mientras que la clase base `.light` representa el LED apagado con un gris oscuro.

Los cuatro botones de control ejecutan una función JavaScript asíncrona que construye un payload con los tres campos booleanos, envía una petición `POST` a la API y recarga la página para reflejar el cambio visual:

```javascript
async function setState(color) {
    const payload = { red: false, yellow: false, green: false };
    if (color !== 'off') payload[color] = true;
    const res = await fetch('/temperature/api/semaphore/', {
        method: 'POST',
        headers: { 'Content-Type': 'application/json', 'X-Requested-With': 'XMLHttpRequest' },
        body: JSON.stringify(payload)
    });
    const data = await res.json();
    if (res.ok) {
        document.getElementById('status').textContent = 'Actualizado';
        location.reload();
    } else {
        document.getElementById('status').textContent = 'Error: ' + JSON.stringify(data);
    }
}
```

La navegación entre los dos módulos se realiza mediante un enlace ubicado en el encabezado del dashboard de temperatura (`temperature/templates/temperature_show.html`), que contiene un botón con la etiqueta "Semáforo →" que apunta a `/temperature/api/semaphore/`. De manera simétrica, la página del semáforo incluye un enlace "← Temperatura" que regresa al dashboard de monitoreo ambiental.

## Firmware embebido integrado (4.final.ino)

El archivo `4.final.ino` constituye la versión definitiva del firmware, combinando las funcionalidades de los tres sketches anteriores en un solo bucle. El flujo de ejecución es secuencial y se repite cada dos segundos:

1. Verifica la conectividad WiFi; si está desconectado, espera dos segundos y reintenta.
2. Lee temperatura, humedad y temperatura en Fahrenheit del sensor DHT11.
3. Si la lectura es válida, calcula el índice de calor y envía los cuatro valores (temperature, humidity, heat_index, token) mediante HTTP POST al endpoint `/temperature/api/store/`.
4. Independientemente del resultado del paso anterior, realiza una consulta HTTP GET al endpoint `/temperature/api/semaphore/`.
5. Si la respuesta tiene código 200, parsea el cuerpo JSON buscando las subcadenas `"red":true`, `"yellow":true` y `"green":true` mediante el método `indexOf`, y aplica el nivel lógico correspondiente a cada LED.

```cpp
// Consulta del semáforo (fragmento de 4.final.ino)
HTTPClient httpSem;
httpSem.begin(semaphoreURL);
httpSem.addHeader("Accept", "application/json");

int code = httpSem.GET();

if (code == 200) {
    String body = httpSem.getString();
    // Parseo manual de JSON
    bool r = body.indexOf("\"red\":true") >= 0;
    bool y = body.indexOf("\"yellow\":true") >= 0;
    bool g = body.indexOf("\"green\":true") >= 0;

    digitalWrite(LED_R, r ? HIGH : LOW);
    digitalWrite(LED_Y, y ? HIGH : LOW);
    digitalWrite(LED_G, g ? HIGH : LOW);
}
httpSem.end();
```

El parseo del JSON se realiza mediante `indexOf` en lugar de utilizar una biblioteca como `ArduinoJson`. Esta decisión reduce el consumo de memoria en el ESP32 a costa de fragilidad ante cambios en el formato de respuesta: si el servidor modificara el orden de los campos o incluyera espacios adicionales, el parseo fallaría silenciosamente. Es una compensación típica en sistemas embebidos con recursos limitados.

La asignación de pines para los LEDs es `LED_R = 12`, `LED_Y = 14` y `LED_G = 27`, todos configurados como `OUTPUT` y inicializados en `LOW` durante el `setup()`. El sensor DHT11 utiliza el pin digital 4.

## Flujo de operación representativo

El ciclo completo del sistema, desde que un operador pulsa un botón en la interfaz web hasta que el LED físico se enciende, sigue estos pasos:

1. El operador hace clic en "Rojo" en `semaphore_show.html`.
2. El navegador ejecuta `setState('red')`, que envía `POST /temperature/api/semaphore/` con payload `{"red":true,"yellow":false,"green":false}`.
3. Django recibe la petición en `SemaphoreViewSet.update`, valida los datos con `SemaphoreSerializer`, actualiza los campos del modelo `SemaphoreState` y persiste en SQLite.
4. El ESP32, en su ciclo de dos segundos, ejecuta `GET /temperature/api/semaphore/`.
5. Django responde con `{"red":true,"yellow":false,"green":false,"updated_at":"..."}`.
6. El ESP32 parsea la respuesta y ejecuta `digitalWrite(LED_R, HIGH)`.
7. El LED rojo físico se enciende.

Este flujo ilustra el patrón de comunicación *polling* desde el actuador hacia el servidor, a diferencia del patrón *push* (WebSocket) utilizado en el sentido inverso para las lecturas del sensor.

# Resultados

El sistema completo es funcional y cumple con los dos objetivos principales: registrar lecturas ambientales y controlar remotamente un semáforo LED. Las siguientes evidencias del código respaldan esta afirmación:

- **API de almacenamiento de temperatura.** El endpoint `POST /temperature/api/store/` recibe datos, los persiste en SQLite y los retransmite por WebSocket al dashboard. La vista `TemperatureViewSet.store` utiliza el canal `temperature_updates` del layer de Channels para notificar a todos los clientes conectados.

- **API de consulta y actualización del semáforo.** El endpoint `POST /temperature/api/semaphore/` acepta cambios de estado y los persiste inmediatamente. El endpoint `GET /temperature/api/semaphore/` devuelve el estado actual en formato JSON o HTML según el cliente.

- **Dashboard de monitoreo ambiental.** La plantilla `temperature_show.html` presenta en una sola página: la última lectura en tarjetas con indicación visual, estadísticas agregadas (mínimo, máximo, promedio), un gráfico de líneas con Chart.js que muestra la evolución de temperatura y humedad, un gráfico de dispersión, un filtro por hora y una tabla de registros paginable y ordenable. La conexión WebSocket actualiza todos estos elementos en tiempo real sin recargar la página.

- **Interfaz de control del semáforo.** La plantilla `semaphore_show.html` es funcional y permite encender y apagar cada uno de los tres LEDs desde cualquier navegador conectado a la red del servidor.

- **Firmware integrado.** El sketch `4.final.ino` ejecuta correctamente la lectura del DHT11 y la consulta del semáforo en un solo ciclo de dos segundos, como lo demuestra la salida serial que alterna entre los bloques "SENSOR" y "SEMÁFORO" en cada iteración.

La evolución del firmware a través de cuatro versiones progresivas demuestra un proceso de desarrollo incremental: primero se domina el sensor, luego la conectividad WiFi, luego el actuador LED por separado, y finalmente se integra todo en un programa cohesivo. Este enfoque es pedagógicamente sólido y reduce la superficie de error en cada etapa.

# Limitaciones y mejoras

**Sin WebSocket para el semáforo.** A diferencia del módulo de temperatura, que utiliza Django Channels para notificaciones en tiempo real, el semáforo se basa exclusivamente en polling: el ESP32 consulta el estado cada dos segundos y la interfaz web recarga la página completa tras cada actualización. Esto introduce latencia de hasta dos segundos en el actuador y una experiencia de usuario entrecortada en el navegador. Una mejora natural sería agregar un `SemaphoreConsumer` similar a `TemperatureConsumer` que notifique cambios de estado a través de WebSocket, tanto al dashboard como al ESP32 si este soportara WebSocket.

**Parseo JSON manual en el firmware.** La técnica de buscar subcadenas con `indexOf` para extraer valores booleanos del JSON es frágil. Si el servidor modificara el formato de respuesta (por ejemplo, agregando espacios, cambiando el orden de los campos o incluyendo campos adicionales), el parseo fallaría sin previo aviso. Se recomienda incorporar la biblioteca `ArduinoJson` para un parseo robusto.

**Autenticación y seguridad.** El servidor Django tiene `DEBUG = True`, `ALLOWED_HOSTS = ["*"]` y `CORS_ALLOW_ALL_ORIGINS = True`, y todas las vistas utilizan `permission_classes = [AllowAny]`. Esto significa que cualquier dispositivo en la red (o en Internet, si el servidor está expuesto) puede enviar lecturas de temperatura o modificar el estado del semáforo sin ninguna restricción. En un despliegue real, se deben habilitar tokens de autenticación, restringir orígenes CORS y deshabilitar el modo debug.

**Falta de pruebas automatizadas.** Los archivos `tests.py` de ambas aplicaciones están vacíos. El sistema no cuenta con pruebas unitarias ni de integración que verifiquen el comportamiento de los endpoints, la serialización, el modelo o el consumidor WebSocket.

**Sin reglas de negocio en el semáforo.** El modelo `SemaphoreState` permite combinaciones físicamente imposibles (por ejemplo, los tres LEDs encendidos al mismo tiempo). Una versión futura podría implementar una máquina de estados con transiciones válidas (rojo → rojo+amarillo → verde → amarillo → rojo, etc.), ya sea en la capa de validación del serializador o mediante un campo `CharField` con opciones predefinidas.

**Credenciales WiFi hardcodeadas.** Tanto en `3.cont_semaphore.ino` como en `4.final.ino`, el SSID y la contraseña de la red WiFi están escritos en código fuente (`const char* ssid = "wifi_tt"`, `const char* password = "12345678"`). Esto impide cambiar la red sin recompilar y reflashear el microcontrolador. La práctica recomendada es leer estas credenciales desde una tarjeta SD, EEPROM o mediante WiFi Manager en tiempo de ejecución.

# Conclusiones

El sistema implementado demuestra la viabilidad de construir una aplicación IoT completa utilizando Django como backend REST, Django Channels para comunicación en tiempo real, y un ESP32 con firmware Arduino para la capa de sensores y actuadores. La incorporación del módulo `semaphoree` agrega la capacidad de actuación remota que complementa al módulo de sensado `temperature`, cerrando el ciclo de lectura–decisión–acción que define a los sistemas ciberfísicos.

La decisión de separar las funcionalidades en dos aplicaciones Django independientes fue acertada: cada una tiene su propio modelo, serializador, vistas y plantillas, lo que facilita el mantenimiento y la evolución independiente. El uso de ViewSets con acciones personalizadas (`@action(detail=False, methods=['get', 'post'])`) proporciona una API RESTful limpia sin necesidad de configuración adicional de routers.

El firmware `4.final.ino`, al integrar en un solo bucle la publicación de lecturas y la consulta del semáforo, representa un punto de partida sólido para desarrollos futuros más complejos. La arquitectura general del sistema es extensible: agregar nuevos sensores o actuadores requiere únicamente crear nuevas aplicaciones Django y los correspondientes módulos de firmware que implementen el protocolo HTTP definido por la API.

Para una siguiente versión, las prioridades deberían ser: habilitar autenticación mediante tokens, reemplazar el polling del semáforo por WebSocket, escribir pruebas automatizadas, y migrar la base de datos a PostgreSQL o MariaDB para soportar cargas de trabajo mayores. Asimismo, la lógica del semáforo podría evolucionar hacia una máquina de estados formal que refleje el comportamiento de un semáforo vehicular real.

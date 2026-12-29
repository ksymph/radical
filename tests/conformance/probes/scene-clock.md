A second scene reads Time.timeSinceLevelLoad from Awake, OnEnable, activeSceneChanged, sceneLoaded,
Start and its first Update. The initial scene's clock equals Time.time. A Single load resets the clock
between OnEnable and activeSceneChanged even when paused. An additive load preserves it.

OnLevelWasLoaded runs only on a subsequent Single load, after OnEnable and before the clock reset.
The persistent probe and new scene script declare the int and parameterless overloads in opposite
orders. Unity picks the first declaration, starts an IEnumerator receiver and calls disabled scripts
on active objects. The persistent count at sceneLoaded avoids assuming an order across GameObjects.

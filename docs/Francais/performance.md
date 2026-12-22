# Performance

## Conditions

| | |
|---|---|
| Processeur | Intel i7-13700H (portable), threads fixés sur des coeurs performance avec `taskset` |
| Fréquence | gouverneur `powersave`, turbo actif, aucun coeur isolé |
| Outils | GCC 13.3, `-O3 -march=native -g` |
| Système | Linux 7.0 |

Ces mesures proviennent d'un portable partagé et non d'un serveur réglé. Des écarts de plusieurs dizaines de pourcents entre deux exécutions sont normaux.

## Benchmarks de bout en bout

Médiane de 11 exécutions, avec l'étendue du débit entre exécutions.

| Charge | Débit (ordres/s) | p50 | p95 | p99 | p99.9 |
|---|---|---|---|---|---|
| `--benchmark` (100 000 ordres synthétiques) | 1,53 M (1,51 à 1,56) | 186 ns | 1,52 µs | 3,62 µs | 8,18 µs |
| `--replay-benchmark` (échantillon NASDAQ) | 1,78 M (1,74 à 1,88) | 112 ns | 346 ns | 526 ns | 1,36 µs |

```bash
taskset -c 4,6 ./build/engine --benchmark --orders 100000
taskset -c 4,6 ./build/engine --replay-benchmark data/nasdaq_sample.csv
```

Le **débit** est le nombre d'ordres traités divisé par le temps réel, du début de la boucle du producteur à la fin du thread d'appariement. Il inclut la génération des ordres pour `--benchmark` ; la lecture du CSV est exclue de `--replay-benchmark`.

La **latence** est le temps passé dans `dispatchOrder()` pour un ordre : recherche du carnet, appariement, renouvellements iceberg et annotation des transactions. Elle n'inclut **pas** `submit()`, l'attente dans la file ni les entrées-sorties.

L'**attente en file** est affichée à part et atteint ici quelques millisecondes. Le producteur soumet plus vite que le moteur ne consomme, la file reste donc pleine. Elle traduit la saturation et non la latence d'un ordre en charge normale.

Le flux synthétique tire des prix uniformes dans [148, 152] et des quantités dans [1, 100], sur 3 symboles et les 6 types d'ordres à probabilité égale (graine 42) : 133 180 transactions, 19 527 rejets. L'échantillon NASDAQ ne contient que des ordres limites : 26 263 transactions.

## Mesures isolées

`tests/test_matching_performance.cpp`, `test_cancel_performance.cpp` et `test_nasdaq_backtest.cpp`. Un seul thread fixé sur un coeur, médiane de 5 exécutions.

```bash
taskset -c 4 ./build/tests --gtest_filter='*Performance*:*Nasdaq*'
```

| Mesure | Ce qui est chronométré | État du carnet | p50 | p90 | p99 |
|---|---|---|---|---|---|
| match, no cross | `match()` sans transaction | 100 ordres par côté | sous la résolution | sous la résolution | sous la résolution |
| match, mixed flow | `match()` après insertion d'un ordre | 50 niveaux par côté, côté et prix aléatoires | 33 ns | 76 ns | 110 ns |
| match, NASDAQ sample | `match()` après chaque insertion | construit à partir de l'échantillon | sous la résolution | 63 ns | 149 ns |
| match, 1 fill | `match()` produisant une transaction | l'ordre entrant est seul de son côté | 1036 ns | 1093 ns | 1104 ns |
| match, sweep of 100 orders | un `match()` produisant 100 transactions | 100 ordres en attente à un même prix | 3,20 µs | 3,50 µs | 4,42 µs |
| cancel, random in queue | `cancel()` d'un ordre | 10 000 ordres à un même prix | 17 ns | 29 ns | 41 ns |
| submit + processAll, 1 fill | `submit()` puis `processAll()`, une transaction | comme « 1 fill » | 1,10 µs | 1,12 µs | 1,45 µs |

Les six premières lignes excluent l'insertion de l'ordre ; la dernière couvre tout le chemin mono-thread. Le surcoût de l'horloge (environ 15 à 30 ns) est soustrait ; des valeurs de quelques nanosecondes ne sont pas significatives.

« 1 fill » et le balayage incluent environ 1 µs de parcours du bitmap, car l'exécution vide un côté du carnet (voir plus bas). C'est un pire cas, pas le coût d'une exécution ordinaire.

## Comparaisons

Médiane de 11 exécutions.

**Sans verrou contre mutex** (`--benchmark-compare`, pool et file remplacés, même code d'appariement) :

| | Sans verrou | Mutex |
|---|---|---|
| Débit (ordres/s) | 1,58 M (1,55 à 1,64) | 1,18 M (1,14 à 1,22) |

Le rapport des médianes est d'environ 1,3. Il varie d'une série d'exécutions à l'autre.

**Price ladder contre `std::map`** (`--benchmark-compare-book`, 50 000 niveaux, un thread) :

| Opération (ops/s) | Price ladder | `std::map` | Rapport |
|---|---|---|---|
| Insertion, un ordre par niveau | 238 M | 11,3 M | 21x |
| Vente au marché vidant un niveau | 55,8 M | 24,2 M | 2,3x |

La référence `std::map` maintient aussi une `unordered_map` de l'identifiant vers le prix, comprise dans son coût d'insertion. Les niveaux sont contigus, le cas le plus favorable au price ladder.

## Profilage

Callgrind 3.22, collecte limitée à `dispatchOrder()`. Il compte des **instructions** et non du temps : les défauts de cache et les erreurs de prédiction de branchement n'apparaissent pas.

```bash
valgrind --tool=callgrind --collect-atstart=no --toggle-collect='*dispatchOrder*' \
  ./build/engine --benchmark --orders 100000
callgrind_annotate callgrind.out.<pid>
```

### Flux synthétique (111 M d'instructions)

| Coût propre | Part |
|---|---|
| Allocation sur le tas (`malloc`, `free`, `operator new`) | environ 27 % |
| Corps de `dispatchOrder` | 9,0 % |
| `PriceLadder::insert` | 5,3 % |
| Callback de libération | 4,7 % |
| `PriceLadder::canFill` (FOK, POST_ONLY) | 3,8 % |
| `updateBestAsk` + `updateBestBid` | 3,4 % |
| `getOrCreateBook` | 2,6 % |
| `annotateAndRecord` | 2,6 % |
| `PriceLadder::snapshot` | 2,5 % |

Le tableau reprend une sélection du profil à plat ; le code inliné de la bibliothèque standard y figure séparément. L'allocation sur le tas arrive en tête : le `vector<Trade>` renvoyé par chaque appariement, la liste des renouvellements et la table de hachage des icebergs.

### Échantillon NASDAQ (23,1 M d'instructions)

| Coût propre | Part |
|---|---|
| Corps de `dispatchOrder` | 19 % |
| `memset` (allocation des 8 carnets, une seule fois) | 19 % |
| `PriceLadder::insert` | 10 % |
| `getOrCreateBook` | 6 % |
| `PriceLadder::snapshot` | 6 % |

### Vidage d'un côté (`submit + processAll, 1 fill`)

```bash
valgrind --tool=callgrind --collect-atstart=no --toggle-collect='*processAll*' \
  ./build/tests --gtest_filter='EnginePerformanceTest.*'
```

`updateBestAsk()` représente **88 %** des instructions, environ 8 200 par appel : une fois la dernière vente disparue, elle parcourt le bitmap jusqu'au bout de la plage de prix.

## Pistes

Dans l'ordre suggéré par les profils :

1. Ajouter un niveau récapitulatif au bitmap des prix, ou compter les ordres par côté pour éviter la recherche quand un côté est vide.
2. Transmettre les transactions à un callback ou à un tampon réutilisé au lieu de renvoyer un nouveau `std::vector`.
3. Remplacer l'`unordered_map` des icebergs par un tableau indexé par case du pool.

`perf` n'a pas été utilisé, l'accès sans privilèges étant désactivé sur la machine de test. `perf record -g ./build/engine --benchmark` donnerait des chiffres en temps pour confirmer ces résultats.

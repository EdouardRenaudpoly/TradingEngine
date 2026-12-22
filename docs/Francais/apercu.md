# Aperçu

TradingSim est un moteur d'appariement à priorité prix-temps : il reçoit des ordres, tient un carnet par symbole et produit des transactions. C'est un projet d'étude, pas un coeur de bourse de production.

## Architecture

```
Fichier CSV / générateur
        |  submit()                 thread producteur
        v
   MemoryPool  ->  SPSCQueue
                      |  processAll()   thread d'appariement
                      v
                 dispatchOrder()
                      v
             PriceLadder (un par symbole)
                      v
             transactions -> statistiques, Metrics, TradeStore (SQLite)
```

- `MatchingEngine` possède le pool d'ordres, la file, les carnets et l'état des ordres iceberg.
- `PriceLadder` est le carnet d'un symbole : un tableau de niveaux de prix par côté.
- `MemoryPoolVersioned` préalloue 65 535 objets `Order`.
- `SPSCQueue` est un tampon circulaire de 4 096 cases (4 095 utilisables).

`submit()` prend un ordre dans le pool, l'horodate avec le TSC et le place dans la file. `processAll()` retire chaque ordre, l'apparie selon son type et enregistre la latence de traitement.

Le moteur fonctionne soit sur un seul thread (`submit()` puis `processAll()`, utilisé par `--replay` et la plupart des tests), soit avec un thread d'appariement dédié (`startMatcherThread()`, utilisé par les benchmarks).

## Types d'ordres

| Type | Comportement |
|---|---|
| LIMIT | Apparie ce qui croise, le reste demeure dans le carnet. |
| MARKET | Prend la liquidité à tout prix, annule le reste. |
| IOC | Apparie jusqu'à son prix limite, annule le reste. |
| FOK | Rejeté si la quantité visible ne permet pas de l'exécuter en entier. |
| POST_ONLY | Rejeté s'il devait s'exécuter à l'arrivée. |
| ICEBERG | Affiche `peak_size` ; chaque nouvelle tranche repart en fin de file à son prix. |

Le carnet couvre 0,00 à 500,00 avec un pas de 0,01. Les symboles ont au plus 7 caractères.

## Entrées et sorties

Colonnes CSV : `timestamp,symbol,price,quantity,side,trader_id[,type[,peak_size]]`. `side` vaut `BUY` ou `SELL` ; `type` est l'un des noms ci-dessus, `LIMIT` par défaut.

- `--output <fichier>` écrit les métriques par trader en CSV.
- `--db <fichier>` écrit une base SQLite avec une table `trades` (`symbol`, `buyer_id`, `seller_id`, `price`, `quantity`, `timestamp_ns`, `mid_at_fill`, `book_imbalance`) et une table `trader_metrics` (`trader_id`, `pnl`, `volume`, `trade_count`, `vwap`, `slippage`).

Unités : `trades.price` et `trades.mid_at_fill` sont en dollars. `pnl`, `vwap` et `slippage` sont en cents. `pnl` est le flux de trésorerie net (ventes moins achats), sans valorisation au marché. `timestamp_ns` contient des cycles TSC malgré son nom.

`mid_at_fill` et `book_imbalance` décrivent le carnet tel qu'il était à l'arrivée de l'ordre agressif. `mid_at_fill` vaut 0 quand un côté était vide ; ces transactions sont exclues du slippage. Les ordres dont le prix sort de la plage du carnet sont rejetés.

## Données de marché

`data/nasdaq_sample.csv` contient les 50 000 premiers messages Add Order du fichier NASDAQ ITCH v2 du 3 janvier 2003 pour MSFT, CSCO, INTC, KLAC, DELL, GE, IBM et SUNW. Les annulations et les exécutions ne sont pas rejouées : le carnet obtenu n'est donc pas le carnet historique. La colonne `trader_id` contient le numéro de référence ITCH de l'ordre, les métriques par trader n'ont donc pas de sens sur ces données.

`tools/itch_to_csv.py` convertit un fichier texte ITCH v2 (`--help` liste les filtres).

## Limites connues

- Le pool limite à 65 535 le nombre d'ordres vivants. Au-delà, `--replay` écarte les nouveaux ordres et en indique le nombre ; `--replay-benchmark` et `--benchmark` s'arrêtent avec une erreur. Une journée NASDAQ complète dépasse cette limite.
- `PriceLadder` gère l'annulation, mais `MatchingEngine` n'expose aucun appel d'annulation ni de modification.
- Les identifiants d'ordre sont des indices du pool et sont réutilisés.
- Vider un côté du carnet déclenche un parcours du bitmap des prix (voir [performance](performance.md)).
- Un carnet est alloué au premier ordre de son symbole, sur le thread d'appariement.
- Aucune persistance du carnet, pas de passerelle réseau, pas de contrôle de risque.

## Organisation

```
engine/core/book/        types d'ordres, price ladder
engine/core/matching/    moteur d'appariement, métriques par trader
engine/core/primitives/  pool mémoire, file SPSC, mesure TSC
engine/core/io/          rejeu CSV, persistance SQLite
engine/bench/            carnet std::map et pool/file à mutex, pour comparaison seulement
tests/                   tests unitaires et mesures de latence
```

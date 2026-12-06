#Ventelation-system

## Сторонні компоненти і ліцензії

| Компонент | Де | Ліцензія |
| :--- | :--- | :--- |
| FreeRTOS-Kernel V11.1.0 | `firmware/Middlewares/FreeRTOS` (submodule) | MIT |
| QP/C 8.1.6 (Quantum Leaps) | `firmware/Middlewares/qpc` (submodule, тег `v8.1.6`) | GPLv3 (подвійна ліцензія: GPLv3 або комерційна) |

QP/C використано за GPLv3: це навчальна робота з відкритим кодом. Продукт із закритим кодом потребував би комерційної ліцензії Quantum Leaps (https://www.state-machine.com/licensing).

Після клонування: `git submodule update --init` (без цього папки ядер порожні й прошивка не збирається).

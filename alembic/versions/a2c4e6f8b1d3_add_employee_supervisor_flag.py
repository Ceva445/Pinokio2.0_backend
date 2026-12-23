"""Add is_supervisor flag to employees

Revision ID: a2c4e6f8b1d3
Revises: c4e8a2b6d019
Create Date: 2026-12-23 12:00:00.000000

"""
from typing import Sequence, Union

from alembic import op
import sqlalchemy as sa


# revision identifiers, used by Alembic.
revision: str = 'a2c4e6f8b1d3'
down_revision: Union[str, Sequence[str], None] = 'c4e8a2b6d019'
branch_labels: Union[str, Sequence[str], None] = None
depends_on: Union[str, Sequence[str], None] = None


def upgrade() -> None:
    """Upgrade schema.

    Прапорець «керівник» на самому працівникові. Досі звіт WMS прибирав лише
    власників облікових записів з роллю manager — бригадир без акаунта, що
    працює під віртуальним сканером, щоразу спливав у «pracowali bez sprzętu».
    """
    op.add_column(
        'employees',
        sa.Column(
            'is_supervisor',
            sa.Boolean(),
            nullable=False,
            server_default=sa.false(),
        ),
    )
    oznacz_kierownikow()


def oznacz_kierownikow() -> None:
    """Stawia znacznik tym, których raport pomijał już wcześniej.

    Do tej pory wystarczała rola kierownika w Pinokio. Gdyby kolumna ruszyła
    pusta, zaznaczenie "Pomiń kierowników" przestałoby ich pomijać — ten
    krok przepisuje dotychczasowy stan na nowe miejsce, żeby raport po
    wdrożeniu wyglądał dokładnie tak samo.

    Łączymy po loginie bez względu na wielkość liter: w WMS i w kontach
    bywa pisany różnie. Kto konta nie ma, znacznik dostanie ręcznie — po to
    właśnie powstało to pole.
    """
    employees = sa.table(
        'employees',
        sa.column('wms_login', sa.String),
        sa.column('is_supervisor', sa.Boolean),
    )
    users = sa.table(
        'users',
        sa.column('username', sa.String),
        sa.column('role', sa.String),
    )

    kierownicy = sa.select(sa.func.upper(users.c.username)).where(
        users.c.role == 'manager'
    )

    op.execute(
        employees.update()
        .where(employees.c.wms_login.isnot(None))
        .where(sa.func.upper(employees.c.wms_login).in_(kierownicy))
        .values(is_supervisor=True)
    )


def downgrade() -> None:
    """Downgrade schema."""
    op.drop_column('employees', 'is_supervisor')

"""Add service cards (RFID keys that put a reader into service mode)

Revision ID: d9a3c7e1f5b2
Revises: c4e8a2b6d019
Create Date: 2026-12-18 20:10:00.000000

Сервісна картка вводить читач у сервісний режим: плата піднімає власну точку
доступу й міні-сервер, де видно лог, статус і config.txt. Тому список карток —
окрема таблиця, незалежна від кадрів: це ключі від плат, а не перепустки.

Таблиця створюється порожньою. Поки в ній нічого немає, жодна картка в
сервісний режим не введе — крім тих, що вписані руками в SERVICE_CARDS= на
картці SD самої плати.
"""
from typing import Sequence, Union

from alembic import op
import sqlalchemy as sa


# revision identifiers, used by Alembic.
revision: str = 'd9a3c7e1f5b2'
down_revision: Union[str, Sequence[str], None] = 'c4e8a2b6d019'
branch_labels: Union[str, Sequence[str], None] = None
depends_on: Union[str, Sequence[str], None] = None


def upgrade() -> None:
    """Upgrade schema."""
    op.create_table(
        'service_cards',
        sa.Column('id', sa.Integer(), nullable=False),
        sa.Column('rfid', sa.String(length=64), nullable=False),
        sa.Column('label', sa.String(length=100), nullable=False, server_default=''),
        sa.Column('is_active', sa.Boolean(), nullable=False, server_default=sa.true()),
        sa.Column('created_at', sa.DateTime(), nullable=False, server_default=sa.func.now()),
        sa.Column('created_by_id', sa.Integer(), nullable=True),
        sa.ForeignKeyConstraint(['created_by_id'], ['users.id'], ),
        sa.PrimaryKeyConstraint('id'),
    )
    op.create_index(op.f('ix_service_cards_rfid'), 'service_cards', ['rfid'], unique=True)


def downgrade() -> None:
    """Downgrade schema."""
    op.drop_index(op.f('ix_service_cards_rfid'), table_name='service_cards')
    op.drop_table('service_cards')
